#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <format>
#include <fstream>
#include <optional>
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
