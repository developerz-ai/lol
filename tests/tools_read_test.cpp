#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"

#include "support/der_key.hpp"
#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_small_fakes.hpp"

#include <boost/asio/thread_pool.hpp>
#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <fstream>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using lol::test::must;
using lol::test::ToolHarness;

namespace {

bool has(const std::string& s, std::string_view part) {
    return s.find(part) != std::string::npos;
}

lol::tools::ToolResult
read(ToolHarness& h, std::string_view path, std::int64_t offset = 0, std::int64_t limit = 0) {
    boost::json::object args{{"path", path}};
    if (offset != 0) {
        args["offset"] = offset;
    }
    if (limit != 0) {
        args["limit"] = limit;
    }
    return h.call(lol::tools::read_tool(), args);
}

} // namespace

TEST_CASE("read: missing file suggests similar siblings", "[tools][read]") {
    ToolHarness h;
    put(h.dir, "config.toml", "");
    put(h.dir, "README.md", "");
    const auto r = read(h, (h.dir / "confg.toml").string());
    CHECK(r.is_error);
    CHECK(has(r.content, "did you mean"));
    CHECK(has(r.content, "config.toml"));
    CHECK_FALSE(has(r.content, "README.md"));
}

TEST_CASE("read: missing parent says so", "[tools][read]") {
    ToolHarness h;
    const auto r = read(h, (h.dir / "no/such/file").string());
    CHECK(r.is_error);
    CHECK(has(r.content, "does not exist"));
}

TEST_CASE("read: binary file is refused with its size", "[tools][read]") {
    ToolHarness h;
    put(h.dir, "blob.bin", std::string("ab\0cd", 5));
    const auto r = read(h, "blob.bin");
    CHECK(r.is_error);
    CHECK(has(r.content, "binary file (5 bytes)"));
    // What PowerShell's `>` writes: text, with the command that shows it.
    put(h.dir, "w.txt", std::string("\xFF\xFEh\0i\0", 6));
    const auto utf16 = read(h, "w.txt");
    CHECK(utf16.is_error);
    CHECK(has(utf16.content, "is UTF-16 text (6 bytes)"));
    CHECK(has(utf16.content, "iconv -f UTF-16"));
}

TEST_CASE("read: numbered lines relative to cwd, BOM and CR hidden", "[tools][read]") {
    ToolHarness h;
    put(h.dir,
        "a.txt",
        "\xEF\xBB\xBF"
        "one\r\ntwo\r\n");
    const auto r = read(h, "a.txt");
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "1: one\n2: two");
}

TEST_CASE("read: empty file", "[tools][read]") {
    ToolHarness h;
    put(h.dir, "e.txt", "");
    CHECK(read(h, "e.txt").content == "(empty file)");
}

TEST_CASE("read: offset and limit page, with the next offset", "[tools][read]") {
    ToolHarness h;
    std::string text;
    for (int i = 1; i <= 10; ++i) {
        text += "l" + std::to_string(i) + "\n";
    }
    put(h.dir, "p.txt", text);
    const auto r = read(h, "p.txt", 3, 2);
    CHECK(r.content == "3: l3\n4: l4\n… more lines follow; continue with offset=5");
    CHECK(read(h, "p.txt", 9).content == "9: l9\n10: l10");
    CHECK(has(read(h, "p.txt", 50).content, "past the end: the file has 10 lines"));
}

TEST_CASE("read: a negative offset counts from the end", "[tools][read]") {
    // TS13: `offset: -20`, for the end of a log, showed its first page and did not say so.
    ToolHarness h;
    put(h.dir, "p.txt", "l1\nl2\nl3\nl4");
    CHECK(read(h, "p.txt", -2).content == "3: l3\n4: l4");
    CHECK(read(h, "p.txt", -3, 1).content == "2: l2\n… more lines follow; continue with offset=3");
    CHECK(read(h, "p.txt", -50).content == "1: l1\n2: l2\n3: l3\n4: l4"); // shorter than asked
    put(h.dir, "empty.txt", "");
    CHECK(read(h, "empty.txt", -5).content == "(empty file)");
    std::string big; // paged through the mapping
    for (int i = 1; i <= 200'000; ++i) {
        big += "line " + std::to_string(i) + "\n";
    }
    put(h.dir, "big.log", big);
    CHECK(read(h, "big.log", -1).content == "200000: line 200000");
}

TEST_CASE("read: a line is whole whatever its length", "[tools][read]") {
    // macOS: lines of 256, 512, … bytes ran over the buffer of libc++ 22's format_to.
    ToolHarness h;
    std::string want;
    for (std::size_t n = 1; n <= 2000; n = n % 256 == 1 ? n + 254 : n + 1) {
        const std::string line(n, 'x');
        put(h.dir, "one.txt", line + "\nend");
        want = "1: " + line + "\n2: end";
        INFO(n << " bytes");
        CHECK(read(h, "one.txt").content == want);
    }
}

TEST_CASE("read: long lines are cut", "[tools][read]") {
    ToolHarness h;
    put(h.dir, "min.js", std::string(5000, 'x'));
    const auto r = read(h, "min.js");
    CHECK(has(r.content, "line cut at 2000 of 5000 chars"));
    CHECK(r.content.size() < 2100);
}

TEST_CASE("read: big files page by bytes under the result cap", "[tools][read]") {
    ToolHarness h;
    std::string text;
    for (int i = 0; i < 1500; ++i) {
        text += std::string(100, 'y') + "\n";
    }
    put(h.dir, "big.txt", text);
    const auto r = read(h, "big.txt");
    CHECK(r.content.size() < 50 * 1024);
    CHECK(has(r.content, "continue with offset="));
}

TEST_CASE("read: a file of any size is paged, never refused for its size", "[tools][read]") {
    ToolHarness h;
    const auto p = h.dir / "huge.log";
    {
        // Text past the binary sniff, then a sparse hole: no disk used.
        std::ofstream(p) << "first line\n" << std::string(10'000, 'a') << "\n";
    }
    std::filesystem::resize_file(p, 600UZ * 1024 * 1024);
    const auto r = h.call(lol::tools::read_tool(), {{"path", "huge.log"}, {"limit", 1}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "1: first line\n… more lines follow; continue with offset=2");
}

TEST_CASE("read: a mapped file pages exactly as a loaded one", "[tools][read]") {
    ToolHarness h;
    std::string text = "\xEF\xBB\xBF"
                       "bom line\r\n";
    for (int i = 0; i < 30'000; ++i) {
        text +=
            std::format("line {} {}\r\n", i, std::string(static_cast<std::size_t>(i % 50), 'z'));
    }
    text += std::string(5000, 'L') + "\n" + "last";
    REQUIRE(text.size() > lol::tools::kMapAboveBytes);
    put(h.dir, "big.txt", text);
    put(h.dir, "small.txt", text.substr(0, 400'000) + "\n" + std::string(5000, 'L') + "\nlast");
    // The same lines through both paths: the first page, a middle page and the long line.
    for (const auto& [offset, limit] :
         std::vector<std::pair<int, int>>{{1, 50}, {1025, 7}, {2048, 3}}) {
        const auto mapped = read(h, "big.txt", offset, limit);
        const auto loaded = read(h, "small.txt", offset, limit);
        CHECK(mapped.content == loaded.content);
    }
    const auto tail = read(h, "big.txt", 30'002, 5);
    CHECK(has(tail.content, "30002: LLLL"));
    CHECK(has(tail.content, "[line cut at 2000 of 5000 chars]"));
    CHECK(has(tail.content, "30003: last"));
}

TEST_CASE("read: pages up to what is left of the step instead of spilling", "[tools][read]") {
    ToolHarness h;
    std::string text;
    for (int i = 0; i < 2000; ++i) {
        text += std::string(100, 'y') + "\n";
    }
    const auto p = put(h.dir, "big.txt", text);
    lol::tools::StepBudget step(20UZ * 1024);
    auto ctx = h.ctx();
    ctx.step = &step;
    const auto r = lol::test::run(h.io, lol::tools::read_tool().run({{"path", "big.txt"}}, ctx));
    CHECK(r.content.size() < 18UZ * 1024);
    CHECK(has(r.content, "continue with offset="));
    CHECK(h.agent.files.seen(p));
    // A spilled page is no read: whoever spills it (executor, loop) forgets these paths.
    CHECK(r.forget_on_spill == std::vector<std::filesystem::path>{p});
    // Nothing useful left of the step: say so, record nothing.
    const auto q = put(h.dir, "other.txt", text);
    lol::tools::StepBudget spent(1024);
    ctx.step = &spent;
    const boost::json::object other{{"path", "other.txt"}};
    const auto none = lol::test::run(h.io, lol::tools::read_tool().run(other, ctx));
    CHECK(has(none.content, "output budget is spent"));
    CHECK_FALSE(h.agent.files.seen(q));
}

TEST_CASE("read: the page grows with the model's window", "[tools][read]") {
    ToolHarness h;
    std::string text;
    for (int i = 0; i < 5000; ++i) {
        text += std::string(100, 'y') + "\n";
    }
    put(h.dir, "big.txt", text);
    auto ctx = h.ctx();
    ctx.context_window = 1'000'000;
    const auto wide = lol::test::run(h.io, lol::tools::read_tool().run({{"path", "big.txt"}}, ctx));
    const auto narrow = read(h, "big.txt");
    CHECK(narrow.content.size() < 50UZ * 1024);
    CHECK(wide.content.size() > 150UZ * 1024);
    CHECK(has(wide.content, "continue with offset=2001")); // the line limit still holds
}

TEST_CASE("read: diff takes the path literally and leaves only whole snapshots", "[tools][read]") {
    ToolHarness h;
    const auto git = [&](const std::string& args) {
        const auto command =
            std::format("cd '{}' && git {} >/dev/null 2>&1", h.dir.path().string(), args);
        REQUIRE(std::system(command.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
    };
    git("init -q -b main");
    git("-c user.email=t@t -c user.name=t commit -q --allow-empty -m base");
    put(h.dir, "[id].tsx", "bracket\n");
    put(h.dir, "i.tsx", "plain\n"); // what `[id].tsx` matches as a glob pathspec
    git("add -A");
    git("-c user.email=t@t -c user.name=t commit -q -m change");
    h.repo_root = h.dir.path();
    const auto hunks =
        h.call(lol::tools::read_tool(), {{"diff", "HEAD~1..HEAD"}, {"path", "[id].tsx"}});
    REQUIRE_FALSE(hunks.is_error);
    CHECK(has(hunks.content, "+bracket"));
    CHECK_FALSE(has(hunks.content, "+plain"));
    for (const auto& e : std::filesystem::directory_iterator(h.dir / "tmp/lol/diff")) {
        CHECK(e.path().extension() == ".diff"); // no half-written temp file left
        // a patch may hold private lines: readable by its owner alone, whatever the umask
        CHECK((e.status().permissions() & std::filesystem::perms::all) ==
              (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write));
    }
}

TEST_CASE("read: a page of a diff says that a key is left out, not what to do with the file",
          "[tools][read]") {
    // Failure first: it told to change the other lines with edit, and that a write is refused.
    ToolHarness h;
    const auto git = [&](const std::string& args) {
        const auto command =
            std::format("cd '{}' && git {} >/dev/null 2>&1", h.dir.path().string(), args);
        REQUIRE(std::system(command.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
    };
    git("init -q -b main");
    git("-c user.email=t@t -c user.name=t commit -q --allow-empty -m base");
    put(h.dir,
        "k.pem",
        std::format(
            "{}\n{}-----END PRIVATE KEY-----\n", lol::test::kPemBegin, lol::test::pem_body(1600)));
    git("add -A");
    git("-c user.email=t@t -c user.name=t commit -q -m change");
    h.repo_root = h.dir.path();
    const auto r = h.call(lol::tools::read_tool(), {{"diff", "HEAD~1..HEAD"}, {"path", "k.pem"}});
    REQUIRE_FALSE(r.is_error);
    CHECK_FALSE(lol::test::holds_part_of_pem(r.content));
    CHECK(has(r.content, "a key over several lines, which is left out here]"));
    CHECK_FALSE(has(r.content, "edit"));
}

TEST_CASE("read: diff lists a range's files by churn, then pages one file's hunks",
          "[tools][read]") {
    ToolHarness h;
    const auto git = [&](const std::string& args) {
        const auto command =
            std::format("cd '{}' && git {} >/dev/null 2>&1", h.dir.path().string(), args);
        REQUIRE(std::system(command.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
    };
    git("init -q -b main");
    git("-c user.email=t@t -c user.name=t commit -q --allow-empty -m base");
    put(h.dir, "small.txt", "one\n");
    std::string many;
    for (int i = 0; i < 300; ++i) {
        many += std::format("line {}\n", i);
    }
    put(h.dir, "big.txt", many);
    git("add -A");
    git("-c user.email=t@t -c user.name=t commit -q -m change");
    h.repo_root = h.dir.path();
    const auto list = h.call(lol::tools::read_tool(), {{"diff", "HEAD~1..HEAD"}});
    REQUIRE_FALSE(list.is_error);
    CHECK(has(list.content, "diff HEAD~1..HEAD: 2 files, +301 −0, by churn"));
    CHECK(has(list.content, "1: +300 −0 big.txt\n2: +1 −0 small.txt"));
    CHECK(has(list.content, R"([a file's hunks: read {diff: "HEAD~1..HEAD", path: "big.txt"}])"));
    const auto hunks = h.call(lol::tools::read_tool(),
                              {{"diff", "HEAD~1..HEAD"}, {"path", "big.txt"}, {"limit", 10}});
    REQUIRE_FALSE(hunks.is_error);
    CHECK(has(hunks.content, "diff HEAD~1..HEAD -- "));
    CHECK(has(hunks.content, "+line 0"));
    CHECK(has(
        hunks.content,
        R"(continue with offset=11: read {diff: "HEAD~1..HEAD", path: "big.txt", offset: 11})"));
    // git's own complaint is the error, for the list and for one file's hunks.
    const auto no_list = h.call(lol::tools::read_tool(), {{"diff", "nosuchref..HEAD"}});
    CHECK(no_list.is_error);
    CHECK(has(no_list.content, "nosuchref"));
    const auto no_hunks =
        h.call(lol::tools::read_tool(), {{"diff", "nosuchref..HEAD"}, {"path", "big.txt"}});
    CHECK(no_hunks.is_error);
    CHECK(has(no_hunks.content, "nosuchref"));
    const auto bad = h.call(lol::tools::read_tool(), {{"diff", "--output=/tmp/x"}});
    CHECK(bad.is_error);
}

TEST_CASE("read: a small diff is shown at once, its hunks under the list", "[tools][read]") {
    ToolHarness h;
    const auto git = [&](const std::string& args) {
        const auto command =
            std::format("cd '{}' && git {} >/dev/null 2>&1", h.dir.path().string(), args);
        REQUIRE(std::system(command.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
    };
    const auto commit = [&] {
        git("add -A");
        git("-c user.email=t@t -c user.name=t commit -q -m change");
    };
    const auto diff = [&] {
        auto r = h.call(lol::tools::read_tool(), {{"diff", "HEAD~1..HEAD"}});
        REQUIRE_FALSE(r.is_error);
        return std::move(r.content);
    };
    git("init -q -b main");
    git("-c user.email=t@t -c user.name=t commit -q --allow-empty -m base");
    h.repo_root = h.dir.path();
    put(h.dir, "a.txt", "one\ntwo\n");
    put(h.dir, "b.txt", "three\n");
    commit();
    // Failure first: two files of three lines were a list, and each took a call more.
    const auto small = diff();
    CHECK(has(small, "1: +2 −0 a.txt\n2: +1 −0 b.txt"));
    CHECK(has(small, "+two"));
    CHECK(has(small, "+three"));
    CHECK_FALSE(has(small, "a file's hunks"));
    // Few lines, and each as long as a file: still a list.
    put(h.dir, "min.js", std::string(40'000, 'x') + "\n");
    commit();
    const auto wide = diff();
    CHECK(has(wide, R"([a file's hunks: read {diff: "HEAD~1..HEAD", path: "min.js"}])"));
    CHECK_FALSE(has(wide, "xxx"));
    // Of a page of the list nobody asked for hunks.
    put(h.dir, "c.txt", "four\n");
    commit();
    const auto paged =
        h.call(lol::tools::read_tool(), {{"diff", "HEAD~1..HEAD"}, {"offset", 1}, {"limit", 1}});
    CHECK_FALSE(has(paged.content, "+four"));
}

TEST_CASE("read: directory listing is capped", "[tools][read]") {
    ToolHarness h;
    for (int i = 0; i < 205; ++i) {
        put(h.dir, "d/f" + std::to_string(1000 + i), "");
    }
    std::filesystem::create_directories(h.dir / "d" / "sub");
    const auto r = read(h, "d");
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "(206 entries)"));
    CHECK(has(r.content, "6 more; use glob"));
    CHECK(has(read(h, "d").content, "f1000"));
}

TEST_CASE("read: an image comes back as an image part", "[tools][read]") {
    ToolHarness h;
    const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + std::string("\0\0\0\rIHDR", 8);
    put(h.dir, "x.png", png);
    const auto r = read(h, "x.png");
    CHECK_FALSE(r.is_error);
    const auto image = must(r.image);
    CHECK(image.media_type == "image/png");
    CHECK(image.base64 == "iVBORw0KGgoAAAANSUhEUg==");
}

TEST_CASE("read: records the file for the stale-read guard, even a partial read", "[tools][read]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "a\nb\nc\n");
    CHECK_FALSE(h.agent.files.seen(p));
    read(h, "a.txt", 2, 1);
    CHECK(h.agent.files.seen(p));
    CHECK(h.agent.files.check_fresh(p).has_value());
}

TEST_CASE("read: PDF goes through pdftotext or says it is missing", "[tools][read]") {
    ToolHarness h;
    put(h.dir, "doc.pdf", "%PDF-1.4\n%garbage\n");
    const auto r = read(h, "doc.pdf");
    if (lol::tools::find_program("pdftotext").empty()) {
        CHECK(r.is_error);
        CHECK(has(r.content, "pdftotext is not installed"));
    } else {
        CHECK(r.is_error); // not a valid PDF: pdftotext fails and says so
        CHECK(has(r.content, "pdftotext"));
    }
}

TEST_CASE("read: extracted PDF text past the cap says it was cut", "[tools][read]") {
    ToolHarness h;
    // A stand-in pdftotext, first on PATH, that prints more than read keeps (4 MiB).
    const auto tool =
        put(h.dir, "bin/pdftotext", "#!/bin/sh\nyes 'a line of text' | head -c 5000000\n");
    std::filesystem::permissions(tool, std::filesystem::perms::owner_all);
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread starts
    const char* old = std::getenv("PATH");
    const auto path = tool.parent_path().string() + ":" + (old == nullptr ? "" : old);
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    put(h.dir, "doc.pdf", "%PDF-1.4\n");
    const auto r = read(h, "doc.pdf", 1, 2);
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "1: a line of text"));
    CHECK(has(r.content, "[the extracted text was cut at 4194304 bytes"));
}

TEST_CASE("read: the text of a PDF is cut through no key", "[tools][read]") {
    // Failure first: the 4 MiB that are kept of it ended wherever they did.
    ToolHarness h;
    h.services.scrubber = [] { return lol::test::fake_keys(); };
    const auto lines = (4UZ * 1024 * 1024) - 7 - (lol::test::kFakeKey.size() / 2);
    const auto tool =
        put(h.dir,
            "bin/pdftotext",
            std::format("#!/bin/sh\necho begins\nhead -c {} /dev/zero | tr '\\0' '\\n'\n"
                        "printf '{}\\nmore\\n'\n",
                        lines,
                        lol::test::kFakeKey));
    std::filesystem::permissions(tool, std::filesystem::perms::owner_all);
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread starts
    const char* old = std::getenv("PATH");
    const auto path = tool.parent_path().string() + ":" + (old == nullptr ? "" : old);
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    put(h.dir, "doc.pdf", "%PDF-1.4\n");
    const auto r = read(h, "doc.pdf", static_cast<std::int64_t>(lines) - 2);
    INFO(r.content);
    CHECK(has(r.content, "[the extracted text was cut at 4194304 bytes"));
    CHECK_FALSE(lol::test::holds_cut_key(r.content));
}

TEST_CASE("read: a file is read to its end, not to the size stat reports", "[tools][read][linux]") {
#if !defined(__linux__)
    SKIP("macOS has no file that says 0 bytes and has some");
#endif
    // procfs files report size 0 and cannot be memory-mapped, so only plain reads show them.
    ToolHarness h;
    const auto r = read(h, "/proc/self/status", 1, 5);
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "1: Name:"));
}

TEST_CASE("read: lol's own state dir is refused, with what to do instead", "[tools][read]") {
    // GX10: `read .lol/config.toml` in a dotfiles repo sent lol's provider keys to the model.
    ToolHarness h;
    const lol::test::ScopedEnv home({{"HOME", h.dir.path().c_str()}});
    const auto key = lol::test::put(h.dir, ".lol/config.toml", "key = \"sk-test\"\n");
    auto r = read(h, ".lol/config.toml");
    CHECK(r.is_error);
    CHECK_FALSE(has(r.content, "sk-test"));
    CHECK(has(r.content, "lol's own state"));
    CHECK(has(r.content, "lol init"));
    r = read(h, ".lol/../.lol/./config.toml"); // any spelling of the path
    CHECK(r.is_error);
    CHECK_FALSE(has(r.content, "sk-test"));
    r = read(h, ".lol");
    CHECK(r.is_error);
    // A symlink into it is the same file.
    std::filesystem::create_symlink(key, h.dir / "cfg");
    r = read(h, "cfg");
    CHECK(r.is_error);
    CHECK_FALSE(has(r.content, "sk-test"));
}

TEST_CASE("read: a config.toml linked into a dotfiles repo is refused there too, with its backup",
          "[tools][read]") {
    // ~/.lol/config.toml → ~/dotfiles/lol.toml: the state dir was protected, the file it names and
    // the .bak lol saves beside that file were not.
    ToolHarness h;
    const lol::test::ScopedEnv home({{"HOME", h.dir.path().c_str()}});
    const auto real = lol::test::put(h.dir, "dotfiles/lol.toml", "key = \"sk-test\"\n");
    (void)lol::test::put(h.dir, "dotfiles/lol.toml.bak", "key = \"sk-old\"\n");
    (void)lol::test::put(h.dir, "dotfiles/vimrc", "set nu\n");
    std::filesystem::create_directories(h.dir / ".lol");
    std::filesystem::create_symlink(real, h.dir / ".lol/config.toml");
    auto r = read(h, "dotfiles/lol.toml");
    CHECK(r.is_error);
    CHECK_FALSE(has(r.content, "sk-test"));
    r = read(h, "dotfiles/lol.toml.bak");
    CHECK(r.is_error);
    CHECK_FALSE(has(r.content, "sk-old"));
    CHECK_FALSE(read(h, "dotfiles/vimrc").is_error);
    const auto found = h.call(lol::tools::grep_tool(), {{"pattern", "sk-"}});
    INFO(found.content);
    CHECK_FALSE(has(found.content, "sk-test"));
    CHECK_FALSE(has(found.content, "sk-old"));
}

namespace {

std::string be(std::uint32_t v, int bytes) {
    std::string out;
    for (int i = bytes - 1; i >= 0; --i) {
        out += static_cast<char>((v >> (8U * static_cast<unsigned>(i))) & 0xFFU);
    }
    return out;
}

std::string png_of(std::uint32_t w, std::uint32_t h) {
    return std::string("\x89PNG\r\n\x1a\n", 8) + std::string("\0\0\0\rIHDR", 8) + be(w, 4) +
           be(h, 4) + std::string("\x08\x02\0\0\0", 5);
}

// SOI, an APP0 segment, then a baseline SOF0 frame header.
std::string jpeg_of(std::uint32_t w, std::uint32_t h) {
    return std::string("\xFF\xD8\xFF\xE0", 4) + be(16, 2) +
           std::string("JFIF\0\1\1\0\0\1\0\1\0\0", 14) + std::string("\xFF\xC0", 2) + be(17, 2) +
           "\x08" + be(h, 2) + be(w, 2) + "\x03";
}

} // namespace

TEST_CASE("read: a picture over 8000 px a side is refused with how to cut it", "[tools][read]") {
    // TS1b: a full-page screenshot went out and the provider refused the whole request.
    ToolHarness h;
    put(h.dir, "tall.png", png_of(1280, 9000));
    auto r = read(h, "tall.png");
    CHECK(r.is_error);
    CHECK_FALSE(r.image.has_value());
    CHECK(has(r.content, "1280×9000"));
    CHECK(has(r.content, "8000"));
    CHECK(has(r.content, "-crop"));
    put(h.dir, "wide.jpg", jpeg_of(8001, 100));
    r = read(h, "wide.jpg");
    CHECK(r.is_error);
    CHECK(has(r.content, "8001×100"));
    put(h.dir, "ok.png", png_of(1280, 900));
    r = read(h, "ok.png");
    REQUIRE_FALSE(r.is_error);
    CHECK(r.image.has_value());
    CHECK(has(r.content, "1280×900"));
    put(h.dir, "ok.jpg", jpeg_of(640, 480));
    r = read(h, "ok.jpg");
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "640×480"));
}

TEST_CASE("read: a scanned PDF and a BMP say how to see them", "[tools][read]") {
    // TS12: a scan read as empty text; a BMP as "a binary file", with no way forward.
    ToolHarness h;
    put(h.dir,
        "pic.bmp",
        std::string("BM\x36\0\0\0\0\0\0\0\x36\0\0\0\x28\0\0\0\1\0\0\0\1\0\0\0", 26));
    auto r = read(h, "pic.bmp");
    CHECK(r.is_error);
    CHECK(has(r.content, "a BMP picture"));
    CHECK(has(r.content, "magick"));
    if (lol::tools::find_program("pdftotext").empty()) {
        SKIP("pdftotext is not installed");
    }
    put(h.dir,
        "scan.pdf",
        "%PDF-1.1\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n2 0 obj<</Type/Pages/Kids[3 0 R]"
        "/Count 1>>endobj\n3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]>>endobj\n"
        "trailer<</Root 1 0 R>>\n%%EOF\n");
    r = read(h, "scan.pdf");
    CHECK(r.is_error);
    CHECK(has(r.content, "no text layer"));
    CHECK(has(r.content, "pdftoppm"));
}

namespace {

// A key of three lines, as a config may have one, and what a page shows of a part of it.
constexpr std::string_view kThreeLines = "alpha-1111-alpha\nbravo-2222-bravo\ncharlie-3333-charlie";
const std::string kGone(lol::config::kRedacted);

// A session that knows it. `padding`: behind each file, so that it is loaded, or mapped.
struct KeyRig {
    ToolHarness h;
    std::vector<std::string> secrets{std::string(kThreeLines)};
    lol::config::Scrubber scrubber{secrets};
    std::size_t padding = 0;

    explicit KeyRig(std::size_t padded = 0) : padding(padded) {
        h.services.scrubber = [this] { return &scrubber; };
    }

    KeyRig(const KeyRig&) = delete;
    KeyRig& operator=(const KeyRig&) = delete;
    KeyRig(KeyRig&&) = delete;
    KeyRig& operator=(KeyRig&&) = delete;
    ~KeyRig() = default;

    // The padding, in lines so long that a file with it is read to its end in few pages.
    [[nodiscard]] std::string behind() const {
        std::string out;
        while (out.size() < padding) {
            out += std::string(1000, '.') + "\n";
        }
        return out;
    }

    // The lines [offset, offset + limit) of a file with this text, as the page has them.
    std::string page(const std::string& text, std::int64_t offset, std::int64_t limit) {
        put(h.dir, "f.txt", text + behind());
        auto shown = read(h, "f.txt", offset, limit).content;
        return shown.substr(0, shown.find("\n… more lines follow; "));
    }
};

constexpr std::size_t kMapped = lol::tools::kMapAboveBytes;

} // namespace

TEST_CASE("read: a configured key that goes over line breaks is on no page", "[tools][read]") {
    // Failure first: each line has its number in front, so no scrubber found the key any more, and
    // of a page that starts or ends inside it nobody could tell that this is a part of one.
    KeyRig rig(GENERATE(0UZ, kMapped));
    CAPTURE(rig.padding);
    const auto text = std::format("a = 1\nkey = \"{}\" # mine\nb = 2\nc = 3\n", kThreeLines);
    const std::vector<std::string> lines{"1: a = 1",
                                         "2: key = \"" + kGone,
                                         "3: " + kGone,
                                         "4: " + kGone + "\" # mine",
                                         "5: b = 2",
                                         "6: c = 3"};
    for (std::size_t from = 1; from <= lines.size(); ++from) {
        for (std::size_t count = 1; from + count - 1 <= lines.size(); ++count) {
            CAPTURE(from, count);
            std::string want;
            for (std::size_t i = from; i < from + count; ++i) {
                want += (want.empty() ? "" : "\n") + lines.at(i - 1);
            }
            const auto shown =
                rig.page(text, static_cast<std::int64_t>(from), static_cast<std::int64_t>(count));
            CHECK(shown.starts_with(want));
            // Said where one was taken out, and only there.
            CHECK(shown.contains("over several lines") == want.contains(kGone));
        }
    }
}

TEST_CASE("read: a key within one line is shown, as the later scrubbing knows it",
          "[tools][read]") {
    KeyRig rig(GENERATE(0UZ, kMapped));
    rig.secrets = {std::string(lol::test::kFakeKey), "ends-with-a-break\n"};
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    const auto text = std::format("x = {}\ny = 2\n", lol::test::kFakeKey);
    CHECK(rig.page(text, 1, 2) == std::format("1: x = {}\n2: y = 2", lol::test::kFakeKey));
    // One whose break is its end leaves no mark on the line behind it.
    CHECK(rig.page("x = ends-with-a-break\ny = 2\n", 2, 1) == "2: y = 2");
}

TEST_CASE("read: a line that is cut within a key ends in front of it", "[tools][read]") {
    // Failure first: of a private key on one line, as in JSON, a file that is mapped showed the
    // first 2,000 letters. Only the start of a line is read there, and by that alone nobody knows
    // a key in narrow lines, nor one whose last line is cut behind a few letters.
    KeyRig rig(GENERATE(0UZ, kMapped));
    for (const std::size_t before : {0UZ, 13UZ, 26UZ, 39UZ, 52UZ, 1500UZ, 1990UZ, 2001UZ}) {
        for (const std::size_t width : {8UZ, 12UZ, 64UZ, 5000UZ}) {
            CAPTURE(rig.padding, before, width);
            const auto text = std::format("{}{}\\n{}-----END PRIVATE KEY-----\\n\",\nnext\n",
                                          std::string(before, '.'),
                                          lol::test::kPemBegin,
                                          lol::test::pem_body(3000, width, "", "\\n"));
            const auto line = text.find('\n');
            const auto shown = std::min(before, 2000UZ);
            CHECK(rig.page(text, 1, 2) ==
                  std::format("1: {} … [line cut at {} of {} chars]\n2: next",
                              std::string(shown, '.'),
                              shown,
                              line));
        }
    }
    // One that ends in time is shown, as it is known to whoever scrubs the page.
    const auto whole = std::string(1900, '.') + std::string(lol::test::kFakeKey);
    rig.secrets = {std::string(lol::test::kFakeKey)};
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    CHECK(rig.page(whole + std::string(500, '.') + "\n", 1, 1).starts_with("1: " + whole));
}

TEST_CASE("read: a key whose value ends in a line break is one within its line",
          "[tools][read][write]") {
    // Failure first: `read` hid it as one over several lines, and `write` refused a text without
    // it.
    KeyRig rig(GENERATE(0UZ, kMapped));
    rig.secrets = {"alpha-9876\n"};
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    CHECK(rig.page("key = alpha-9876\nb = 2\n", 1, 2) == "1: key = alpha-9876\n2: b = 2");
    lol::test::read_to_end(rig.h, "f.txt"); // a write needs all of it, the padding too
    const auto r =
        rig.h.call(lol::tools::write_tool(), {{"path", "f.txt"}, {"content", "b = 2\n"}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
}

TEST_CASE("read: the end of a long key is known by its start, and its start by its end",
          "[tools][read]") {
    // As much as a key can be long is searched in front of a page, and behind it.
    KeyRig rig(GENERATE(0UZ, kMapped));
    const auto pem = std::format("{}\n{}-----END PRIVATE KEY-----",
                                 lol::test::kPemBegin,
                                 lol::test::pem_body(12'500)); // RSA of 16,384 bits
    const auto configured = lol::test::pem_body(20'000, 100);  // longer than any private key
    rig.secrets = {configured};
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    for (const auto& key : {pem, configured.substr(0, configured.size() - 1)}) {
        const auto lines = std::ranges::count(key, '\n') + 1;
        CAPTURE(rig.padding, lines);
        for (const auto line : {std::ptrdiff_t{1}, lines - 2, lines}) {
            CHECK(rig.page(key + "\nnext\n", line, 1)
                      .starts_with(std::format("{}: {}\n[", line, kGone)));
        }
        CHECK(rig.page(key + "\nnext\n", lines + 1, 1) == std::format("{}: next", lines + 1));
    }
}

TEST_CASE("read: a mark stands where the key stood, behind a BOM and on a long line",
          "[tools][read]") {
    KeyRig rig(GENERATE(0UZ, kMapped));
    CAPTURE(rig.padding);
    CHECK(rig.page(std::format("\xEF\xBB\xBF{} # mine\nb\n", kThreeLines), 1, 4)
              .starts_with(std::format("1: {0}\n2: {0}\n3: {0} # mine\n4: b\n[", kGone)));
    // With the mark the line is short enough, but only its start was read: it says that it is cut.
    const auto tail = lol::test::pem_letters(300);
    rig.secrets = {"alpha-1111\n" + tail};
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    const auto shown =
        rig.page(std::format("alpha-1111\n{}{}\nb\n", tail, std::string(1800, '.')), 2, 1);
    CHECK(shown.starts_with(std::format("2: {}..", kGone)));
    CHECK(shown.contains("… [line cut at "));
}

TEST_CASE("read: no page has lines of a private key, wherever it starts", "[tools][read]") {
    // `read id_rsa offset=2` had all of the key but its header, which tells that it is one.
    KeyRig rig(GENERATE(0UZ, kMapped));
    const std::string end = GENERATE("\n", "\r\n");
    CAPTURE(rig.padding, end);
    const auto body = lol::test::pem_body(1600, 64, "", end); // 25 lines
    const auto text = std::format("host = a{0}{1}{0}{2}-----END PRIVATE KEY-----{0}host = b{0}",
                                  end,
                                  lol::test::kPemBegin,
                                  body);
    for (const std::int64_t offset : {1, 2, 3, 14, 27, 28, 29}) {
        for (const std::int64_t limit : {1, 5, 100}) {
            CAPTURE(offset, limit);
            const auto shown = rig.page(text, offset, limit);
            CHECK_FALSE(lol::test::holds_part_of_pem(shown));
            CHECK_FALSE(shown.contains("PRIVATE KEY"));
            CHECK(shown.starts_with(offset == 1    ? "1: host = a"
                                    : offset == 29 ? "29: host = b"
                                                   : std::format("{}: {}", offset, kGone)));
        }
    }
    CHECK(rig.page(text, 28, 2).starts_with(std::format("28: {}\n29: host = b", kGone)));
}

TEST_CASE("read: a private key whose string starts in the line above is on no page",
          "[tools][read]") {
    // Failure first: all of it stands in one line, so the page showed that line, for whoever scrubs
    // it later. But a page that starts there has nothing that says how the string is closed.
    KeyRig rig(GENERATE(0UZ, kMapped));
    const auto key = lol::test::der_keys(lol::test::der_seeds().front()).front();
    std::string text = "// web\nk = R\"pem(\n" + key.begin() + ")pem\"";
    for (std::size_t at = 0; at < key.letters.size(); at += 4) { // with no rule but the strings
        const auto piece = key.letters.substr(at, 4);
        text += at % 12 == 4 || at % 28 == 8 ? std::format(" \"{}\"", piece)
                                             : std::format(" R\"pem({})pem\"", piece);
    }
    text += " \"" + key.end() + "\";\nport = 1\n";
    for (const std::int64_t offset : {1, 2, 3, 4}) {
        CAPTURE(rig.padding, offset);
        const auto shown = rig.page(text, offset, 4);
        CHECK_FALSE(shown.contains("(MC4C)"));
        CHECK(shown.contains(std::format("3: {}\";", kGone)) == (offset <= 3));
        CHECK(shown.contains("4: port = 1"));
    }
}

TEST_CASE("read: a file that only names a private key's header is shown as it is",
          "[tools][read]") {
    KeyRig rig(GENERATE(0UZ, kMapped));
    std::string text = std::format("if (text.contains(\"{}\")) {{\n", lol::test::kPemBegin);
    std::string want = "1: " + text;
    for (int i = 2; i <= 40; ++i) {
        const auto line = std::format("    parse(line_{}); // of a key's body\n", i);
        text += line;
        want += std::format("{}: {}", i, line);
    }
    want.pop_back();
    CHECK(rig.page(text, 1, 40) == want);
    CHECK(want.ends_with(rig.page(text, 20, 21)));
}

TEST_CASE("read: a source that defines the header and the END line is shown and can be changed",
          "[tools][read][write][edit]") {
    // Failure first: both lines were «redacted», and neither `write` nor `edit` took the file.
    KeyRig rig(GENERATE(0UZ, kMapped));
    CAPTURE(rig.padding);
    const auto text =
        std::format("PEM_BEGIN = \"{}\"\nPEM_END = \"-----END PRIVATE KEY-----\"\nport = 1\n",
                    lol::test::kPemBegin);
    CHECK(rig.page(text, 1, 3) ==
          std::format(
              "1: PEM_BEGIN = \"{}\"\n2: PEM_END = \"-----END PRIVATE KEY-----\"\n3: port = 1",
              lol::test::kPemBegin));
    lol::test::read_to_end(rig.h, "f.txt"); // the write below needs all of it, the padding too
    const boost::json::object edit{
        {"path", "f.txt"},
        {"edits", boost::json::array{{{"old", "PEM_END = \""}, {"new", "PEM_LAST = \""}}}}};
    CHECK_FALSE(rig.h.call(lol::tools::edit_tool(), edit).is_error);
    CHECK_FALSE(
        rig.h.call(lol::tools::write_tool(), {{"path", "f.txt"}, {"content", text + "# more\n"}})
            .is_error);
}

TEST_CASE("read: a key is found whatever line ends it or the file has", "[tools][read]") {
    KeyRig rig(GENERATE(0UZ, kMapped));
    CAPTURE(rig.padding);
    std::string dos;
    std::string mixed;
    for (const char c : kThreeLines) {
        dos += c == '\n' ? "\r\n" : std::string(1, c);
        mixed += c == '\n' && mixed.size() < 20 ? "\r\n" : std::string(1, c);
    }
    for (const auto& configured : {std::string(kThreeLines), dos, mixed}) {
        rig.secrets = {configured};
        rig.scrubber = lol::config::Scrubber{rig.secrets};
        for (const auto& written : {std::string(kThreeLines), dos, mixed}) {
            CAPTURE(configured, written);
            const auto text = std::format("a\r\nkey = {} # mine\r\nb\n", written);
            CHECK(rig.page(text, 1, 5)
                      .starts_with(std::format("1: a\n2: key = {0}\n3: {0}\n4: {0} # mine\n5: b\n[",
                                               kGone)));
            CHECK(rig.page(text, 3, 1).starts_with(std::format("3: {}\n[", kGone)));
        }
    }
}

TEST_CASE("read: a private key in narrow lines shows none of them", "[tools][read]") {
    // Failure first: under 16 letters a line it was taken for a header that a source names.
    KeyRig rig(GENERATE(0UZ, kMapped));
    const std::string before = GENERATE("", "    ", "\t# ");
    const std::string end = GENERATE("\n", "\r\n");
    for (const std::size_t width : {1UZ, 8UZ, 12UZ, 64UZ}) {
        CAPTURE(rig.padding, before, end, width);
        const auto text = std::format("key: |{2}{0}{1}{2}{3}{0}-----END PRIVATE KEY-----{2}b: 2{2}",
                                      before,
                                      lol::test::kPemBegin,
                                      end,
                                      lol::test::pem_body(256, width, before, end));
        const auto last = static_cast<std::int64_t>(3 + (256 + width - 1) / width); // its END line
        std::string want = "1: key: |\n";
        for (std::int64_t n = 2; n <= last; ++n) {
            want += std::format("{}: {}{}\n", n, n == 2 ? before : "", kGone);
        }
        want += std::format("{}: b: 2\n[", last + 1);
        CHECK(rig.page(text, 1, last + 1).starts_with(want));
        for (const std::int64_t n : {std::int64_t{3}, last}) { // and a page that starts in it
            CHECK(rig.page(text, n, 1).starts_with(std::format("{}: {}\n[", n, kGone)));
        }
    }
}

TEST_CASE("read: a key over the breaks of long lines, and one that a signature follows",
          "[tools][read]") {
    KeyRig rig(GENERATE(0UZ, kMapped));
    CAPTURE(rig.padding);
    // Lines whose shown part ends before the key begins, inside it, and behind it.
    for (const std::size_t before : {10UZ, 1990UZ, 2500UZ, 40'000UZ}) {
        for (const std::size_t behind : {10UZ, 1990UZ, 40'000UZ}) {
            CAPTURE(before, behind);
            const auto text = std::format(
                "{}{}{}\nnext\n", std::string(before, '.'), kThreeLines, std::string(behind, '.'));
            for (const std::int64_t offset : {1, 2, 3}) {
                const auto shown = rig.page(text, offset, 4);
                CHECK_FALSE(shown.contains("-1111-"));
                CHECK_FALSE(shown.contains("-2222-"));
                CHECK_FALSE(shown.contains("-3333-"));
                CHECK(shown.contains("\n4: next"));
                CHECK(shown.contains("[line cut at ") ==
                      ((offset == 1 && before >= 1990) || behind >= 1990));
            }
        }
    }
    // A key that ends in the name of a parameter leaves its value to nobody.
    rig.secrets = {"alpha-1111\nbravo-2222&X-Amz-Sig"};
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    const auto url = std::format("x{}nature={} y\n", rig.secrets.front(), std::string(64, 'a'));
    CHECK(rig.page(url, 2, 1).starts_with(std::format("2: {0}nature={0} y", kGone)));
}

TEST_CASE("read: a file whose page lacks a key counts as read for edits, not for a write",
          "[tools][read][write]") {
    // Or the model writes the page back as it has it, and the user's key is gone.
    KeyRig rig(GENERATE(0UZ, kMapped));
    const auto text = std::format("a = 1\nkey = \"{}\"\nb = 2\n{}", kThreeLines, rig.behind());
    const auto path = put(rig.h.dir, "f.txt", text);
    const auto write = [&](std::string_view key) {
        const auto r =
            rig.h.call(lol::tools::write_tool(),
                       {{"path", "f.txt"}, {"content", std::format("a = 1\nkey = \"{}\"\n", key)}});
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(has(r.content, "change the other lines with edit"));
        CHECK_FALSE(has(r.content, "write again")); // that one would be refused as well
        CHECK_FALSE(has(r.content, "read the rest first"));
    };
    const auto on_disk = [&] {
        std::ifstream f(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    };
    (void)read(rig.h, "f.txt");
    for (int i = 0; i < 2; ++i) {
        write(kGone);
        write("<your key>");              // a mark of the model's own
        (void)read(rig.h, "f.txt", 5, 1); // a page without the key makes up for nothing
    }
    CHECK(on_disk() == text);
    boost::json::object edit{{"path", "f.txt"},
                             {"edits", boost::json::array{{{"old", "b = 2"}, {"new", "b = 3"}}}}};
    const auto edited = rig.h.call(lol::tools::edit_tool(), std::move(edit));
    INFO(edited.content);
    CHECK_FALSE(edited.is_error);
    CHECK(on_disk().contains(kThreeLines));
    CHECK(on_disk().contains("b = 3"));
}

TEST_CASE("write: a key that read does not show is not lost, whatever came before",
          "[tools][read][write][edit]") {
    // Failure first: what a page lacked was noted by the last call that recorded the file, so an
    // edit, then a page of a line without the key, let a text without it through.
    KeyRig rig(GENERATE(0UZ, kMapped));
    const std::string end = GENERATE("\n", "\r\n");
    CAPTURE(rig.padding, end);
    const auto with_ends = [&end](std::string_view text) {
        std::string out;
        for (const char c : text) {
            out += c == '\n' ? end : std::string(1, c);
        }
        return out;
    };
    const auto text =
        with_ends(std::format("a = 1\nkey = \"{}\"\nb = 2\nc = 3\n{}", kThreeLines, rig.behind()));
    const auto path = put(rig.h.dir, "f.txt", text);
    const auto on_disk = [&] {
        std::ifstream f(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    };
    const auto edit = [&](std::string_view old, std::string_view with) {
        const auto done = rig.h.call(
            lol::tools::edit_tool(),
            {{"path", "f.txt"}, {"edits", boost::json::array{{{"old", old}, {"new", with}}}}});
        INFO(done.content);
        REQUIRE_FALSE(done.is_error);
    };
    const auto refused = [&](std::string_view content) {
        const auto before = on_disk();
        const auto r =
            rig.h.call(lol::tools::write_tool(), {{"path", "f.txt"}, {"content", content}});
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(has(r.content, "change the other lines with edit"));
        for (const auto line : std::views::split(kThreeLines, '\n')) { // quotes none of the key
            CHECK_FALSE(has(r.content, std::string_view(line)));
        }
        CHECK(on_disk() == before);
    };
    refused("a = 1\nb = 2\n"); // never read
    (void)read(rig.h, "f.txt");
    edit("b = 2", "b = 3");
    (void)read(rig.h, "f.txt", 6, 1);
    refused("a = 1\nb = 3\nc = 3\n");
    refused("a = 1\nkey = \"<your key>\"\nb = 3\nc = 3\n"); // a mark of the model's own
    refused(std::format("a = 1\nkey = \"{}\"\nb = 3\n", kThreeLines.substr(0, 40)));
    (void)read(rig.h, "f.txt");
    rig.h.agent.files.forget(path); // the page was spilled
    (void)read(rig.h, "f.txt", 6, 1);
    refused("a = 1\nb = 3\nc = 3\n");
    // With the key in it, it is a write as any other, whatever its line ends are. The lines whose
    // key read does not show count as shown.
    lol::test::read_to_end(rig.h, "f.txt");
    const auto whole = std::format("key = \"{}\"\nb = 4\n", kThreeLines);
    const auto r = rig.h.call(lol::tools::write_tool(), {{"path", "f.txt"}, {"content", whole}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(on_disk().contains(with_ends(kThreeLines)));
}

TEST_CASE("read: looking for keys costs no more in a bigger file", "[tools][read][concurrency]") {
    ToolHarness h;
    boost::asio::thread_pool pool(2); // the search runs there, as in a session
    h.services.blocking = pool.get_executor();
    std::string lines;
    for (int i = 0; i < 100'000; ++i) {
        lines += "a line without a key\n";
    }
    const auto file = [&](std::string_view name, std::uint64_t size) {
        std::ofstream(h.dir / name) << lines;
        std::filesystem::resize_file(h.dir / name, size); // a hole behind them: no disk used
    };
    file("small.log", 3UZ * 1024 * 1024);
    file("big.log", 600UZ * 1024 * 1024);
    for (const std::int64_t offset : {1, 50'000}) {
        const auto searched = [&](std::string_view name) {
            const auto before = lol::config::bytes_searched();
            CHECK(has(read(h, name, offset, 10).content, ": a line without a key\n"));
            return lol::config::bytes_searched() - before;
        };
        CAPTURE(offset);
        const auto small = searched("small.log");
        CHECK(small > 0);
        CHECK(small < 100UZ * 1024); // ten lines, and as much as a key is long on both sides
        CHECK(searched("big.log") == small);
    }
    pool.join();
}
