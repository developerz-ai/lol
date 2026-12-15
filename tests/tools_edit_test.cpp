#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"
#include <sys/stat.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

using lol::test::ToolHarness;
namespace json = boost::json;

namespace {

json::object one_edit(const std::filesystem::path& path,
                      std::string_view old,
                      std::string_view replacement,
                      bool all = false) {
    json::object e{{"old", old}, {"new", replacement}};
    if (all) {
        e["all"] = true;
    }
    return json::object{{"path", path.string()}, {"edits", json::array{e}}};
}

bool has(const std::string& s, std::string_view part) {
    return s.find(part) != std::string::npos;
}

boost::asio::awaitable<lol::tools::ToolResult> edit_on(lol::tools::Ctx ctx, json::object args) {
    co_return co_await lol::tools::edit_tool().run(args, ctx);
}

// Reads the file through the tool so the stale-read guard knows it.
void read_it(ToolHarness& h, const std::filesystem::path& p) {
    REQUIRE_FALSE(h.call(lol::tools::read_tool(), {{"path", p.string()}}).is_error);
}

} // namespace

TEST_CASE("edit: missing file says to use write", "[tools][edit]") {
    ToolHarness h;
    const auto r = h.call(lol::tools::edit_tool(), one_edit(h.dir / "nope.txt", "a", "b"));
    CHECK(r.is_error);
    CHECK(has(r.content, "use write"));
}

TEST_CASE("edit: refuses .git and lockfiles", "[tools][edit]") {
    ToolHarness h;
    const auto hook = put(h.dir, ".git/hooks/pre-commit", "exit 0\n");
    CHECK(has(h.call(lol::tools::edit_tool(), one_edit(hook, "0", "1")).content, ".git/"));
    const auto lock = put(h.dir, "Cargo.lock", "x\n");
    CHECK(has(h.call(lol::tools::edit_tool(), one_edit(lock, "x", "y")).content, "lockfile"));
    CHECK(slurp(h.dir, "Cargo.lock") == "x\n");
}

TEST_CASE("edit: miss returns the nearest numbered lines and changes nothing", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "alpha\nbeta\ngamma\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "beta\ngamma\ndelta", "x"));
    CHECK(r.is_error);
    CHECK(has(r.content, "2: beta"));
    CHECK(slurp(h.dir, "a.txt") == "alpha\nbeta\ngamma\n");
}

TEST_CASE("edit: already applied", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "new line\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "old line", "new line"));
    CHECK(r.is_error);
    CHECK(has(r.content, "already applied"));
}

TEST_CASE("edit: ambiguous old names the lines; all:true replaces every one", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x\ny\nx\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x", "z"));
    CHECK(r.is_error);
    CHECK(has(r.content, "lines 1, 3"));
    const auto all = h.call(lol::tools::edit_tool(), one_edit(p, "x", "z", true));
    CHECK_FALSE(all.is_error);
    CHECK(slurp(h.dir, "a.txt") == "z\ny\nz\n");
}

TEST_CASE("edit: an old that overlaps itself is ambiguous", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "banana\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "ana", "ANA"));
    CHECK(r.is_error);
    CHECK(has(r.content, "overlapping"));
    CHECK(slurp(h.dir, "a.txt") == "banana\n");
    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "ana", "ANA", true)).is_error);
    CHECK(slurp(h.dir, "a.txt") == "bANAna\n");
}

TEST_CASE("edit: many matches name ten lines, then a count", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", std::string(100000, 'x'));
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x", "y"));
    CHECK(r.is_error);
    CHECK(has(r.content,
              "old matches 100000 places (lines 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 and "
              "99990 more)"));
}

TEST_CASE("edit: a result past the size budget is refused before it is built", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", std::string(4096, 'x'));
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x", std::string(4096, 'y'), true));
    CHECK(r.is_error);
    CHECK(has(r.content, "edit refuses results over"));
    CHECK(slurp(h.dir, "a.txt") == std::string(4096, 'x'));
}

TEST_CASE("edit: overlapping edits are refused, nothing written", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "abcdef\n");
    read_it(h, p);
    const json::object args{{"path", p.string()},
                            {"edits",
                             json::array{json::object{{"old", "abcd"}, {"new", "1"}},
                                         json::object{{"old", "cdef"}, {"new", "2"}}}}};
    const auto r = h.call(lol::tools::edit_tool(), args);
    CHECK(r.is_error);
    CHECK(has(r.content, "overlap"));
    CHECK(slurp(h.dir, "a.txt") == "abcdef\n");
}

TEST_CASE("edit: a failing edit in the list writes none of them", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "one\ntwo\n");
    read_it(h, p);
    const json::object args{{"path", p.string()},
                            {"edits",
                             json::array{json::object{{"old", "one"}, {"new", "1"}},
                                         json::object{{"old", "three"}, {"new", "3"}}}}};
    CHECK(h.call(lol::tools::edit_tool(), args).is_error);
    CHECK(slurp(h.dir, "a.txt") == "one\ntwo\n");
}

TEST_CASE("edit: stale read asks to re-read", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "one\n");
    read_it(h, p);
    put(h.dir, "a.txt", "one changed by someone\n");
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "one", "1"));
    CHECK(r.is_error);
    CHECK(has(r.content, "read it again"));
}

TEST_CASE("edit: freshness is judged on the bytes the edit is planned on", "[tools][edit]") {
    // The planned bytes differ from what was read: refused, even if a later reread could match.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "one\n");
    read_it(h, p);
    put(h.dir, "a.txt", "one two\n");
    CHECK(h.call(lol::tools::edit_tool(), one_edit(p, "one", "1")).is_error);
    CHECK(slurp(h.dir, "a.txt") == "one two\n");
    CHECK_FALSE(h.agent.files.check_fresh(p, "one two\n").has_value());
    CHECK(h.agent.files.check_fresh(p, "one\n").has_value());
}

TEST_CASE("edit: a symlink to a protected file is refused", "[tools][edit]") {
    ToolHarness h;
    (void)put(h.dir, ".git/config", "[core]\n");
    std::filesystem::create_symlink(h.dir / ".git/config", h.dir / "notes.txt");
    const auto r = h.call(lol::tools::edit_tool(), one_edit(h.dir / "notes.txt", "[core]", "[x]"));
    CHECK(r.is_error);
    CHECK(has(r.content, "resolves to"));
    CHECK(slurp(h.dir, ".git/config") == "[core]\n");
}

TEST_CASE("edit: a never-read file takes only a unique exact match", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "int  a;\nint b;\n");
    CHECK(h.call(lol::tools::edit_tool(), one_edit(p, "int a;\n", "int c;\n")).is_error);
    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "int b;", "int d;")).is_error);
    CHECK(slurp(h.dir, "a.txt") == "int  a;\nint d;\n");
}

TEST_CASE("edit: multiple edits against the original, with counts", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "a\nb\nc\nd\n");
    read_it(h, p);
    const json::object args{{"path", p.string()},
                            {"edits",
                             json::array{json::object{{"old", "a\n"}, {"new", "A\nA2\n"}},
                                         json::object{{"old", "c\n"}, {"new", ""}}}}};
    const auto r = h.call(lol::tools::edit_tool(), args);
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "ok: 2 edits, +2 −2");
    CHECK(slurp(h.dir, "a.txt") == "A\nA2\nb\nd\n");
    // a second edit right after its own write is fresh
    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "d", "D")).is_error);
}

TEST_CASE("edit: whitespace rung is reported", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "def f():\n    return 1\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(),
                          one_edit(p, "def f():\n  return 1\n", "def f():\n    return 2\n"));
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "ignoring indentation"));
    CHECK(slurp(h.dir, "a.py") == "def f():\n    return 2\n");
}

TEST_CASE("edit: CRLF file keeps CRLF, BOM kept, untouched lines byte-identical", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir,
                       "w.txt",
                       "\xEF\xBB\xBF"
                       "one\r\ntwo\r\nthree\r\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "two\nthree", "2\n3"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "w.txt") == "\xEF\xBB\xBF"
                                   "one\r\n2\r\n3\r\n");
}

TEST_CASE("edit: XML-escaped arguments are unescaped on a miss", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.cpp", "if (a < b) {}\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "a &lt; b", "a &lt;= b"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.cpp") == "if (a <= b) {}\n");
}

TEST_CASE("edit: may_write refusal (files_owned)", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x\n");
    auto ctx = h.ctx();
    ctx.may_write = [](const std::filesystem::path&) -> std::expected<void, std::string> {
        return std::unexpected(std::string("owned by worker-2"));
    };
    const auto r = lol::test::run(h.io, lol::tools::edit_tool().run(one_edit(p, "x", "y"), ctx));
    CHECK(r.is_error);
    CHECK(has(r.content, "owned by worker-2"));
}

TEST_CASE("edit: ownership is checked where a symlink lands", "[tools][edit]") {
    ToolHarness h;
    const auto owned = put(h.dir, "theirs/a.txt", "x\n");
    std::filesystem::create_symlink(owned, h.dir / "mine.txt");
    auto ctx = h.ctx();
    ctx.may_write = [&](const std::filesystem::path& p) -> std::expected<void, std::string> {
        if (std::filesystem::weakly_canonical(p) == std::filesystem::weakly_canonical(owned)) {
            return std::unexpected(std::string("owned by worker-2"));
        }
        return {};
    };
    const auto r = lol::test::run(
        h.io, lol::tools::edit_tool().run(one_edit(h.dir / "mine.txt", "x", "y"), ctx));
    CHECK(r.is_error);
    CHECK(has(r.content, "owned by worker-2"));
    CHECK(slurp(h.dir, "theirs/a.txt") == "x\n");
}

TEST_CASE("edit: parallel edits to one file serialise and both land", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "first\nsecond\n");
    boost::asio::thread_pool pool(2);
    // Each call has its own agent state (two agents) so neither trips the other's stale check.
    lol::tools::AgentState a;
    lol::tools::AgentState b;
    auto run_one =
        [&](lol::tools::AgentState& agent, const std::string& old, const std::string& replacement) {
            const lol::tools::Ctx ctx{.cwd = h.dir.path(),
                                      .repo_root = {},
                                      .scratch_dir = h.dir / "tmp",
                                      .session_id = "s",
                                      .call_id = old,
                                      .services = h.services,
                                      .agent = agent,
                                      .step = nullptr,
                                      .may_write = {}};
            return boost::asio::co_spawn(
                pool, edit_on(ctx, one_edit(p, old, replacement)), boost::asio::use_future);
        };
    auto f1 = run_one(a, "first", "FIRST");
    auto f2 = run_one(b, "second", "SECOND");
    CHECK_FALSE(f1.get().is_error);
    CHECK_FALSE(f2.get().is_error);
    pool.join();
    CHECK(slurp(h.dir, "a.txt") == "FIRST\nSECOND\n");
    CHECK(h.locks.size() == 0);
}

TEST_CASE("edit: keeps the file mode", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "run.sh", "echo a\n");
    REQUIRE(::chmod(p.c_str(), 0750) == 0);
    read_it(h, p);
    REQUIRE_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "a", "b")).is_error);
    struct stat st{};
    REQUIRE(::stat(p.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0750);
}

TEST_CASE("edit: an overlapping second match on a looser rung is ambiguous, nothing written",
          "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x \nx \nx \n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x\nx\n", "y\ny\n"));
    CHECK(r.is_error);
    CHECK(has(r.content, "overlapping places (lines 1, 2)"));
    CHECK(slurp(h.dir, "a.txt") == "x \nx \nx \n");
}

TEST_CASE("edit: a unique loose match still edits", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x \ny \nz \n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x\ny\n", "a\nb\n"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "a\nb\nz \n");
}

TEST_CASE("edit: the size budget counts the bytes really removed and added in a CRLF file",
          "[tools][edit]") {
    ToolHarness h;
    const std::string big(3UZ * 1024 * 1024, 'a');
    const auto p = put(h.dir, "a.txt", "head\r\n" + big + "\r\ntail\r\n");
    read_it(h, p);
    const std::string other(3UZ * 1024 * 1024, 'b');
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, big, other));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "head\r\n" + other + "\r\ntail\r\n");
}

TEST_CASE("edit: `alias/../file` edits the file the kernel names, through the symlink",
          "[tools][edit]") {
    ToolHarness h;
    std::filesystem::create_directories(h.dir / "real" / "sub");
    (void)put(h.dir, "real/file", "same text\n");
    (void)put(h.dir, "file", "same text\n"); // what a lexical `alias/..` names
    std::filesystem::create_directory_symlink(h.dir / "real" / "sub", h.dir / "alias");
    const auto via = h.dir / "alias" / ".." / "file";
    read_it(h, via);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(via, "same", "new"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "real/file") == "new text\n");
    CHECK(slurp(h.dir, "file") == "same text\n");
}
