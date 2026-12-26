// The symbol index behind grep {def} / grep {refs}: the per-language definition table, the git
// parsers it is fed from, the cache keyed by content, and the tool end to end in a temp repo.

#include "lol/tools/builtin.hpp"
#include "lol/tools/index.hpp"
#include "lol/tools/index_git.hpp"

#include "support/tools_fakes.hpp"

#include <boost/asio/thread_pool.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <ranges>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

using lol::test::put;
using lol::test::TempDir;
using lol::test::ToolHarness;
using namespace lol::tools;
using symbols::Def;
using symbols::Lang;

namespace {

std::vector<std::string> names(const std::vector<Def>& defs) {
    std::vector<std::string> out;
    for (const auto& d : defs) {
        out.push_back(d.name);
    }
    return out;
}

boost::json::object cmd(std::string c) {
    return {{"command", std::move(c)}};
}

} // namespace

TEST_CASE("index: a line that only calls, declares or returns is no definition", "[tools][index]") {
    const auto defs = symbols::parse_defs(Lang::c_cpp,
                                          "int helper(int);\n"
                                          "  return helper(3);\n"
                                          "  if (x) {\n"
                                          "  auto v = make(1);\n"
                                          "TEST_CASE(\"x\", \"[y]\") {\n"
                                          "class Fwd;\n"
                                          "  } else if (y) {\n");
    CHECK(defs.empty());
}

TEST_CASE("index: C and C++ definitions", "[tools][index]") {
    const auto defs = symbols::parse_defs(Lang::c_cpp,
                                          "#define MAX_LEN 10\n"
                                          "namespace lol::tools {\n"
                                          "class Walker final : public Base {\n"
                                          "struct Item {\n"
                                          "enum class Lang : std::uint8_t {\n"
                                          "using Words = std::vector<std::string>;\n"
                                          "static int count_lines(std::string_view text) {\n"
                                          "WalkStats Walker::run() {\n"
                                          "Walker::Walker(const WalkOptions& o)\n"
                                          "    [[nodiscard]] bool empty() const noexcept {\n");
    CHECK(names(defs) == std::vector<std::string>{"MAX_LEN",
                                                  "lol::tools",
                                                  "Walker",
                                                  "Item",
                                                  "Lang",
                                                  "Words",
                                                  "count_lines",
                                                  "Walker::run",
                                                  "Walker::Walker",
                                                  "empty"});
    CHECK(defs[6].line == 7);
}

TEST_CASE("index: definitions in the other languages", "[tools][index]") {
    struct Row {
        Lang lang;
        const char* text;
        std::vector<std::string> want;
    };

    for (const auto& r : std::vector<Row>{
             {.lang = Lang::python,
              .text = "class Store(Base):\n    async def get(self):\nMAX = 3\nx = f()\n",
              .want = {"Store", "get", "MAX"}},
             {.lang = Lang::js_ts,
              .text = "export async function load() {\nexport class Api {\ninterface Opts {\n"
                      "const run = async (a) => {\n  render(props) {\n  if (x) {\n",
              .want = {"load", "Api", "Opts", "run", "render"}},
             {.lang = Lang::go,
              .text = "func (s *Server) Serve(l net.Listener) error {\ntype Server struct {\n",
              .want = {"Serve", "Server"}},
             {.lang = Lang::rust,
              .text = "pub(crate) async fn fetch() {\nimpl Foo {\npub struct Foo;\n",
              .want = {"fetch", "Foo"}},
             {.lang = Lang::jvm,
              .text = "public final class Main {\n    private static int add(int a) {\n"
                      "fun greet(name: String) {\n",
              .want = {"Main", "add", "greet"}},
             {.lang = Lang::ruby,
              .text = "module Billing\n  def self.charge!\n",
              .want = {"Billing", "charge!"}},
             {.lang = Lang::shell,
              .text = "build_all() {\nfunction clean {\n",
              .want = {"build_all", "clean"}},
         }) {
        INFO(r.text);
        CHECK(names(symbols::parse_defs(r.lang, r.text)) == r.want);
    }
}

TEST_CASE("index: languages by extension, bundles left out", "[tools][index]") {
    CHECK(symbols::language_of("src/a.cpp") == Lang::c_cpp);
    CHECK(symbols::language_of("x/y.tsx") == Lang::js_ts);
    CHECK(symbols::language_of("main.go") == Lang::go);
    CHECK_FALSE(symbols::language_of("README.md"));
    CHECK_FALSE(symbols::language_of("web/app.min.js"));
    CHECK_FALSE(symbols::language_of(".bashrc"));
}

TEST_CASE("index: a name finds its qualified definitions", "[tools][index]") {
    CHECK(symbols::name_matches("Walker::run", "run"));
    CHECK(symbols::name_matches("Walker::run", "Walker::run"));
    CHECK(symbols::name_matches("lol::Walker::run", "Walker::run"));
    CHECK(symbols::name_matches("api.load", "load"));
    CHECK_FALSE(symbols::name_matches("Walker::run", "Other::run"));
    CHECK_FALSE(symbols::name_matches("rerun", "run"));
}

TEST_CASE("index: git's file lists parse", "[tools][index]") {
    using namespace std::string_literals;
    const auto staged = gitq::parse_ls_files_stage("100644 aaa 0\tsrc/a.cpp\0"s
                                                   "160000 bbb 0\tsub\0"s
                                                   "100644 ccc 1\tc.cpp\0"s
                                                   "100644 ddd 2\tc.cpp\0"s
                                                   "100644 eee 3\tc.cpp\0"s);
    REQUIRE(staged.size() == 2);
    CHECK(staged[0].path == "src/a.cpp");
    CHECK(staged[0].oid == "aaa");
    CHECK(staged[1].path == "c.cpp"); // in conflict: once, read from disk
    CHECK(staged[1].oid.empty());
    // modify/delete: only stages 1 and 3 (DU), or 1 and 2 (UD); the survivor is still listed
    const auto du = gitq::parse_ls_files_stage("100644 a1 1\td.cpp\0"s
                                               "100644 a3 3\td.cpp\0"s
                                               "100644 b1 1\tu.cpp\0"s
                                               "100644 b2 2\tu.cpp\0"s);
    REQUIRE(du.size() == 2);
    CHECK(du[0].path == "d.cpp");
    CHECK(du[1].path == "u.cpp");

    const auto changes = gitq::parse_status(" M a.cpp\0D  gone.cpp\0 D rm.cpp\0?? new.cpp\0"
                                            "MM both.cpp\0UU conflict.cpp\0M  staged.cpp\0"
                                            "UD theirs-gone.cpp\0DU ours-gone.cpp\0"s);
    // Before: UD (deleted by them, ours still on disk) was taken for deleted.
    CHECK(changes.modified ==
          std::vector<std::string>{
              "a.cpp", "both.cpp", "conflict.cpp", "ours-gone.cpp", "theirs-gone.cpp"});
    CHECK(changes.deleted == std::vector<std::string>{"gone.cpp", "rm.cpp"});
    CHECK(changes.untracked == std::vector<std::string>{"new.cpp"});

    const auto tracked =
        gitq::parse_tracked("build/a.o\0src/vendor/x/y.c\0web/app.min.js\0src/build.cpp\0"s);
    CHECK(tracked.dirs == std::vector<std::string>{"build", "src/vendor"});
    CHECK(tracked.files == std::vector<std::string>{"web/app.min.js"});

    CHECK(gitq::parse_generated(
              "v/a.c\0linguist-generated\0unspecified\0"
              "v/a.c\0linguist-vendored\0set\0w.min.js\0linguist-generated\0true\0"s) ==
          std::vector<std::string>{"v/a.c", "w.min.js"});

    const auto sources =
        symbols::sources_of(gitq::RepoFiles{.indexed = {{.oid = "1", .path = "a.cpp"},
                                                        {.oid = "2", .path = "rm.cpp"},
                                                        {.oid = "3", .path = "k.cpp"}},
                                            .changes = {.modified = {"a.cpp"},
                                                        .deleted = {"rm.cpp"},
                                                        .untracked = {"n.cpp", "tmp/lol/x.cpp"}}},
                            "tmp/lol");
    REQUIRE(sources.size() == 3);
    CHECK(sources[0].path == "a.cpp");
    CHECK(sources[0].oid.empty()); // changed on disk: read and hashed
    CHECK(sources[1].oid == "3");
    CHECK(sources[2].path == "n.cpp");
}

TEST_CASE("index: an unchanged file is parsed once, across sessions too", "[tools][index]") {
    const TempDir t;
    (void)put(t, "a.cpp", "int alpha() {\n}\n");
    (void)put(t, "b.py", "def beta():\n    pass\n");
    const std::vector<symbols::Source> files{{.path = "a.cpp", .oid = "oid-a"},
                                             {.path = "b.py", .oid = {}},
                                             {.path = "notes.md", .oid = "oid-n"}};
    {
        symbols::Index index(t / "cache/symbols.tsv");
        CHECK(index.refresh(t.path(), files) == 2);
        CHECK(index.refresh(t.path(), files) == 0);
        const auto hits = index.find("alpha");
        REQUIRE(hits.size() == 1);
        CHECK(hits[0].path == "a.cpp");
        CHECK(hits[0].line == 1);
    }
    symbols::Index again(t / "cache/symbols.tsv"); // a new session reads the cache
    CHECK(again.refresh(t.path(), files) == 0);
    CHECK(again.find("beta").size() == 1);
    // an edit on disk to an untracked file is seen: its key is its bytes
    (void)put(t, "b.py", "def gamma():\n    pass\n");
    CHECK(again.refresh(t.path(), files) == 1);
    CHECK(again.find("beta").empty());
    CHECK(again.find("gamma").size() == 1);
}

TEST_CASE("grep {def}: an unstaged rename is found at once, the old name is gone",
          "[tools][index][grep]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    (void)put(h.dir, "src/shapes.cpp", "int area_of(int w) {\n  return w * w;\n}\n");
    (void)put(h.dir, "src/use.cpp", "int x = area_of(3);\n");
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add src")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    auto r = h.call(grep_tool(), {{"def", "area_of"}});
    CHECK(r.content == "src/shapes.cpp\n1:int area_of(int w) {");
    r = h.call(grep_tool(), {{"refs", "area_of"}});
    CHECK(r.content == "src/use.cpp\n1:int x = area_of(3);");

    // rename the function and move the file on disk alone: git sees nothing staged
    REQUIRE_FALSE(h.call(bash_tool(),
                         cmd("mv src/shapes.cpp src/geo.cpp && "
                             "sed -i 's/area_of/surface_of/' src/geo.cpp"))
                      .is_error);
    const auto status = h.call(bash_tool(), cmd("git status --porcelain --untracked-files=all"));
    CHECK(status.content.find(" D src/shapes.cpp") != std::string::npos);
    CHECK(status.content.find("?? src/geo.cpp") != std::string::npos);
    r = h.call(grep_tool(), {{"def", "surface_of"}});
    CHECK(r.content == "src/geo.cpp\n1:int surface_of(int w) {");
    r = h.call(grep_tool(), {{"def", "area_of"}});
    CHECK(r.content.starts_with("no definition of `area_of` found"));
}

TEST_CASE("grep {def}: a worktree worker searches its own checkout, not the main one",
          "[tools][index][grep]") {
    ToolHarness h;
    const auto main = h.dir.path() / "main";
    const auto wt = h.dir.path() / "wt";
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    (void)put(h.dir, "main/src/a.py", "def shared():\n    pass\n");
    h.cwd = main;
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add src")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git worktree add -q ../wt")).is_error);
    (void)put(h.dir, "wt/src/b.py", "def only_in_worker():\n    pass\n");
    h.repo_root = main; // the session's repo: the worker's cwd is its own worktree
    h.cwd = wt;
    auto r = h.call(grep_tool(), {{"def", "only_in_worker"}});
    CHECK(r.content == "src/b.py\n1:def only_in_worker():");
    r = h.call(grep_tool(), {{"def", "shared"}});
    CHECK(r.content == "src/a.py\n1:def shared():");
    h.cwd = main; // and the main checkout, its own index, still without the worker's file
    r = h.call(grep_tool(), {{"def", "only_in_worker"}});
    CHECK(r.content.starts_with("no definition of `only_in_worker` found"));
}

TEST_CASE("grep {def}: trees outside a repo each keep their own index", "[tools][index][grep]") {
    ToolHarness h;
    (void)put(h.dir, "one/a.py", "def first():\n    pass\n");
    (void)put(h.dir, "two/b.py", "def second():\n    pass\n");
    for (int round = 0; round < 2; ++round) { // the second round reads each tree's cache
        auto r = h.call(grep_tool(), {{"def", "first"}, {"path", "one"}});
        CHECK(r.content == "one/a.py\n1:def first():");
        r = h.call(grep_tool(), {{"def", "second"}, {"path", "two"}});
        CHECK(r.content == "two/b.py\n1:def second():");
    }
}

TEST_CASE("grep: a git that fails is an error, never taken for \"not a repo\"",
          "[tools][index][grep]") {
    ToolHarness h;
    (void)put(h.dir, "a.py", "def f():\n    pass\n");
    std::filesystem::create_directory(h.dir / ".git"); // outside a repo no git is asked
    const TempDir bin;
    const auto git = put(bin, "git", "#!/bin/sh\necho 'fatal: index file corrupt' >&2\nexit 128\n");
    std::filesystem::permissions(git, std::filesystem::perms::owner_all);
    const lol::test::ScopedEnv path({{"PATH", bin.path().c_str()}});
    for (const auto* key : {"def", "pattern"}) {
        const auto r = h.call(grep_tool(), {{key, "f"}});
        INFO(key);
        CHECK(r.is_error);
        CHECK(r.content.find("index file corrupt") != std::string::npos);
    }
    const auto r = h.call(glob_tool(), {{"pattern", "*.py"}});
    CHECK(r.is_error);
    CHECK(r.content.find("index file corrupt") != std::string::npos);
}

TEST_CASE("grep {def}: one of pattern, def or refs", "[tools][index][grep]") {
    ToolHarness h;
    CHECK(h.call(grep_tool(), {}).is_error);
    CHECK(h.call(grep_tool(), {{"def", "a"}, {"refs", "a"}}).is_error);
}

TEST_CASE("grep {def}/{refs} on this repository", "[tools][index][grep][slow]") {
    const std::filesystem::path root(LOL_SOURCE_DIR);
    REQUIRE(std::filesystem::exists(root / "src/lol/tools/walk.cpp"));
    ToolHarness h;
    h.cwd = root;
    h.repo_root = root;
    auto r = h.call(grep_tool(), {{"def", "Walker::run"}});
    INFO(r.content);
    CHECK(r.content.find("src/lol/tools/walk.cpp\n") != std::string::npos);
    r = h.call(grep_tool(), {{"refs", "expand_braces"}, {"path", "src"}});
    INFO(r.content);
    CHECK(r.content.find("src/lol/tools/glob.cpp\n") != std::string::npos);
    // the definition itself is no use of it
    CHECK(r.content.find("expand_braces(std::string_view pattern) {") == std::string::npos);
}

TEST_CASE("index: refreshes on the pool while lookups run, no race",
          "[tools][index][concurrency]") {
    const TempDir t;
    std::vector<symbols::Source> files;
    for (int i = 0; i < 300; ++i) {
        (void)put(t, std::format("f{}.py", i), std::format("def fn_{}():\n    pass\n", i));
        files.push_back(symbols::Source{.path = std::format("f{}.py", i), .oid = {}});
    }
    boost::asio::thread_pool pool(4);
    symbols::Index index(t / "cache/symbols.tsv");
    std::atomic<bool> done{false};
    std::size_t found = 0;
    std::thread reader([&] {
        while (!done.load()) {
            found = std::max(found, index.find("fn_7").size());
            (void)index.near_names("fn_77x", 3);
        }
    });
    CHECK(index.refresh(t.path(), files, pool.get_executor()) == 300);
    CHECK(index.refresh(t.path(), files, pool.get_executor()) == 0);
    done.store(true);
    reader.join();
    CHECK(found <= 1);
    CHECK(index.find("fn_299").size() == 1);
    // a stop leaves what was not parsed for the next refresh
    std::stop_source stop;
    stop.request_stop();
    symbols::Index fresh(t / "other/symbols.tsv");
    CHECK(fresh.refresh(t.path(), files, pool.get_executor(), stop.get_token()) == 0);
    CHECK(fresh.refresh(t.path(), files, pool.get_executor()) == 300);
}

TEST_CASE("index: the same bytes as Python and as C++ keep their own definitions",
          "[tools][index]") {
    const TempDir t;
    // one text in both files: `def area():` is a Python definition, `int volume() {` a C++ one
    const std::string text = "def area():\n    pass\nint volume() {\n}\n";
    (void)put(t, "demo.py", text);
    (void)put(t, "demo.cpp", text);
    symbols::Index index(t / "cache/symbols.tsv");
    const std::vector<symbols::Source> files{{.path = "demo.cpp", .oid = {}},
                                             {.path = "demo.py", .oid = {}}};
    CHECK(index.refresh(t.path(), files) == 2); // before: 1, the second taken from the first
    // Only the C++ table knows `int volume() {`: before, demo.py shared its definitions, or
    // demo.cpp got the Python ones.
    const auto volume = index.find("volume");
    REQUIRE(volume.size() == 1);
    CHECK(volume[0].path == "demo.cpp");
    const auto area = index.find("area");
    CHECK(std::ranges::any_of(area, [](const symbols::Hit& h) { return h.path == "demo.py"; }));
}

TEST_CASE("index: a blob id that no longer names the bytes on disk never caches them",
          "[tools][index]") {
    ToolHarness h;
    (void)put(h.dir, "a.py", "def stale():\n    pass\n");
    // "exit=0 (<ms> ms)\n<oid>\n": the oid is the line after the first
    const auto said = h.call(bash_tool(), cmd("git hash-object a.py")).content;
    const auto from = said.find('\n') + 1;
    const auto oid = said.substr(from, said.find('\n', from) - from);
    REQUIRE(oid.size() == 40);
    // staged meanwhile: the file on disk is new, the oid git gave is the old blob's
    (void)put(h.dir, "a.py", "def fresh():\n    pass\n");
    symbols::Index index(h.dir / "cache/symbols.tsv");
    const std::vector<symbols::Source> files{{.path = "a.py", .oid = oid}};
    CHECK(index.refresh(h.dir.path(), files) == 1);
    CHECK(index.find("fresh").size() == 1);
    // back to the old content: the old blob gives its own definitions, not the fresh ones
    (void)put(h.dir, "a.py", "def stale():\n    pass\n");
    CHECK(index.refresh(h.dir.path(), files) == 1);
    CHECK(index.find("stale").size() == 1);
    CHECK(index.find("fresh").empty());
}

TEST_CASE("index: unchanged untracked files are read but never parsed again", "[tools][index]") {
    const TempDir t;
    std::vector<symbols::Source> files;
    for (int i = 0; i < 200; ++i) {
        const auto path = std::format("u{}.py", i);
        (void)put(t, path, std::format("def f{}():\n    pass\n", i));
        files.push_back({.path = path, .oid = {}});
    }
    symbols::Index index(t / "cache/symbols.tsv");
    CHECK(index.refresh(t.path(), files) == 200);
    CHECK(index.refresh(t.path(), files) == 0);
    CHECK(index.find("f7").size() == 1);
}

TEST_CASE("index: the open checkouts are bounded, the most recent kept", "[tools][index]") {
    const TempDir t;
    const auto first = symbols::index_for(t / "0/symbols.tsv");
    for (int i = 1; i <= 20; ++i) {
        (void)symbols::index_for(t / std::format("{}/symbols.tsv", i));
    }
    // the first was dropped from the registry (its caller still holds it): a new one now
    CHECK(symbols::index_for(t / "0/symbols.tsv") != first);
    const auto recent = symbols::index_for(t / "20/symbols.tsv");
    CHECK(symbols::index_for(t / "20/symbols.tsv") == recent);
}

TEST_CASE("grep: a vendor dir with one handwritten file among generated ones is searched",
          "[tools][index][grep]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    (void)put(h.dir, "vendor/a.cpp", "int needle_a = 1;\n");
    (void)put(h.dir, "vendor/z.cpp", "int needle_z = 1;\n");
    (void)put(h.dir, ".gitattributes", "vendor/a.cpp linguist-generated\n");
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add -A")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    const auto r = h.call(grep_tool(), {{"pattern", "needle_"}});
    // before: vendor/a.cpp alone was asked, and the whole of vendor/ was pruned
    CHECK(r.content.find("vendor/z.cpp") != std::string::npos);
}

TEST_CASE("grep: a .gitattributes counts from the next search on, wherever it is",
          "[tools][index][grep]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    (void)put(h.dir, "app/vendor/lib/a.cpp", "int needle_a = 1;\n");
    (void)put(h.dir, "app/vendor/lib/.gitattributes", "*.md text\n");
    (void)put(h.dir, "app/web/b.min.js", "var needle_b = 1;\n");
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add -A")).is_error);
    int gits = 0;
    h.services.on_spawn = [&gits](pid_t, std::string_view program) {
        gits += program == "git" ? 1 : 0;
        return std::uint64_t{1};
    };
    const auto found = [&h](std::string_view name, const std::string& in = ".") {
        return h.call(grep_tool(), {{"pattern", "needle_"}, {"path", in}}).content.contains(name);
    };
    CHECK(found("a.cpp"));
    CHECK(found("b.min.js"));
    gits = 0;
    CHECK(found("a.cpp"));
    CHECK(gits == 0); // nothing changed: git is not asked again
    // A new one beside the vendored directory, one on the way to a bundle, and the one git tracks
    // inside: before, each of them counted from the next `git add` on.
    (void)put(h.dir, "app/.gitattributes", "vendor/** linguist-generated\n");
    CHECK_FALSE(found("a.cpp"));
    CHECK_FALSE(found("a.cpp", "app")); // asked from below the top as well
    (void)put(h.dir, "app/web/.gitattributes", "*.min.js linguist-generated\n");
    CHECK_FALSE(found("b.min.js"));
    (void)put(h.dir, "app/vendor/lib/.gitattributes", "*.cpp -linguist-generated\n");
    CHECK(found("a.cpp"));
    std::filesystem::remove(h.dir / "app/web/.gitattributes");
    CHECK(found("b.min.js"));
    gits = 0;
    CHECK(found("b.min.js"));
    CHECK(gits == 0);
}

TEST_CASE("grep {def}: an edit staged while git is asked never pairs new bytes with an old blob",
          "[tools][index][grep]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    const std::string id = "-c user.name=t -c user.email=t@example.com";
    (void)put(h.dir, "a.py", "def stale():\n    pass\n");
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git init -q && git add a.py")).is_error);
    REQUIRE_FALSE(h.call(bash_tool(), cmd("git " + id + " commit -qm base")).is_error);
    CHECK(h.call(grep_tool(), {{"def", "stale"}}).content == "a.py\n1:def stale():"); // cached

    // A git whose `status` first rewrites and stages a.py, once: the edit lands between lol's two
    // queries. The real git is found on PATH before PATH is replaced.
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread of this test starts
    const std::string search_path = std::getenv("PATH");
    std::string real;
    for (const auto dir : std::views::split(std::string_view(search_path), ':')) {
        const auto candidate = std::filesystem::path(std::string_view(dir)) / "git";
        if (std::filesystem::exists(candidate)) {
            real = candidate.string();
            break;
        }
    }
    REQUIRE_FALSE(real.empty());
    const TempDir bin;
    (void)put(h.dir, "armed", "");
    const auto git = put(bin,
                         "git",
                         std::format("#!/bin/sh\n"
                                     "for a in \"$@\"; do\n"
                                     "  if [ \"$a\" = status ] && [ -e armed ]; then\n"
                                     "    rm armed\n"
                                     "    printf 'x = 1\\n\\ndef stale():\\n    pass\\n' > a.py\n"
                                     "    '{0}' add a.py\n"
                                     "  fi\n"
                                     "done\n"
                                     "exec '{0}' \"$@\"\n",
                                     real));
    std::filesystem::permissions(git, std::filesystem::perms::owner_all);
    const auto path_value = bin.path().string() + ":" + search_path;
    const lol::test::ScopedEnv path({{"PATH", path_value.c_str()}});
    // Before: ls-files gave the old blob, status saw nothing unstaged, and the cached old blob
    // put `stale` on line 1 of a file that now holds it on line 3.
    CHECK(h.call(grep_tool(), {{"def", "stale"}}).content == "a.py\n3:def stale():");
}
