#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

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

TEST_CASE("read: a file past the load budget names the tools that slice it", "[tools][read]") {
    ToolHarness h;
    const auto p = h.dir / "huge.log";
    {
        std::ofstream(p).put('x');
    }
    std::filesystem::resize_file(p, 600UZ * 1024 * 1024); // sparse: no disk used
    const auto r = h.call(lol::tools::read_tool(), {{"path", "huge.log"}});
    CHECK(r.is_error);
    CHECK(r.content.find("read loads at most") != std::string::npos);
    CHECK(r.content.find("sed -n") != std::string::npos);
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

TEST_CASE("read: a file is read to its end, not to the size stat reports", "[tools][read]") {
    // procfs files report size 0 and cannot be memory-mapped, so only plain reads show them.
    ToolHarness h;
    const auto r = read(h, "/proc/self/status", 1, 5);
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "1: Name:"));
}
