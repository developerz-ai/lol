#include "lol/config/scrub.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/output.hpp"

#include "support/der_key.hpp"
#include "support/fake_key.hpp"
#include "support/platform.hpp"
#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

using lol::tools::OutputCapture;

TEST_CASE("an unwritable spill path is reported, not swallowed", "[tools][output]") {
    OutputCapture c("/dev/null/cannot-write-here/out.log",
                    OutputCapture::Limits{.head_bytes = 10, .tail_bytes = 20, .tail_lines = 2});
    for (int i = 0; i < 10; ++i) {
        c.feed(std::format("line {}\n", i));
    }
    c.finish();
    CHECK(c.truncated());
    CHECK_FALSE(c.spill_error().empty());
    CHECK(c.render().find("full output not saved") != std::string::npos);
}

TEST_CASE("small output is returned whole and never touches disk", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed("hello\nworld\n");
    c.finish();
    CHECK(c.render() == "hello\nworld");
    CHECK_FALSE(c.truncated());
    CHECK_FALSE(std::filesystem::exists(dir / "x.log"));
}

TEST_CASE("the scrubber finds a signed URL in a command's output, however it was cut",
          "[tools][output]") {
    // Whoever has the URL has what it opens: `gh run download`, `aws s3 presign`, a curl trace.
    // (The full log on disk stays as the command wrote it, for the user alone: mode 0600.)
    std::string signature;
    for (int i = 0; i < 32; ++i) {
        signature += "0a";
    }
    const auto line = std::format(
        "GET https://b.example/log.zip?X-Amz-Expires=60&X-Amz-Signature={}&x-id=GetObject 200",
        signature);
    const lol::config::Scrubber scrubber{std::span<const std::string>{}};
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    // Colours inside the value and a chunk that ends in it: what is scrubbed is the cleaned text.
    c.feed(line.substr(0, 90) + "\x1b[1m");
    c.feed(line.substr(90) + "\n");
    c.finish();
    REQUIRE(c.render() == line);
    CHECK(scrubber.scrub(c.render()) ==
          "GET https://b.example/log.zip?X-Amz-Expires=60&X-Amz-Signature=\u00abredacted\u00bb"
          "&x-id=GetObject 200");
    CHECK(scrubber.scrub(c.tail_text(5, 4096)).find(signature) == std::string::npos);
}

TEST_CASE("overflow keeps head and tail and spills everything to the log", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log",
                    OutputCapture::Limits{.head_bytes = 16, .tail_bytes = 1024, .tail_lines = 3});
    for (int i = 1; i <= 100; ++i) {
        c.feed(std::format("line {}\n", i));
    }
    c.finish();
    const auto r = c.render();
    CHECK(c.truncated());
    CHECK(r.starts_with("line 1\nline 2\n"));
    CHECK(r.find("line 98\nline 99\nline 100") != std::string::npos);
    CHECK(r.find("lines elided") != std::string::npos);
    CHECK(r.find("full output: " + (dir / "x.log").string()) != std::string::npos);
    const auto log = slurp(dir, "x.log");
    CHECK(log.starts_with("line 1\n"));
    CHECK(log.ends_with("line 100\n"));
    CHECK(c.lines() == 100);
}

TEST_CASE("what a long output shows stays under one result's cap", "[tools][output]") {
    // Over it the executor cut the shown part once more, to 10 KB that pointed at a file of that
    // part alone.
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    for (int i = 1; i <= 20'000; ++i) {
        c.feed(std::format("src/file{}.cpp:{}: error: {}\n", i, i, std::string(120, 'x')));
    }
    c.finish();
    CHECK(c.render(true).size() < 32UZ * 1024);
    CHECK(c.render(true).size() < lol::tools::kResultCapBytes);
    CHECK(c.render(true).ends_with("full output: " + (dir / "x.log").string()));
}

TEST_CASE("of a failed command the lines left out that say why are shown", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log",
                    OutputCapture::Limits{.head_bytes = 40, .tail_bytes = 60, .tail_lines = 2});
    for (int i = 1; i <= 100; ++i) {
        c.feed(i == 40   ? std::string("src/a.cpp:12:3: error: no member named 'x'\n")
               : i == 41 ? std::string("2 warnings and 1 error generated.\n")
               : i == 42 ? std::string("src/a.cpp:12:3: error: no member named 'x'\n") // once more
                         : std::format("[{}/100] Building CXX object src/error.cpp.o\n", i));
    }
    c.finish();
    const auto failed = c.render(true);
    CHECK(failed.contains("lines elided (from line 1 of the log); of them:\n"
                          "  40: src/a.cpp:12:3: error: no member named 'x'\n"
                          "  41: 2 warnings and 1 error generated.\n…\n"));
    CHECK_FALSE(c.render().contains("no member")); // it ended well: nothing to explain
    // of a background task: ahead of the last lines its reminder shows
    CHECK(c.failures_before(20, 1) == "  40: src/a.cpp:12:3: error: no member named 'x'\n");
    // Failure first: a line without its end, all of it in the log by now, counted as not shown.
    OutputCapture open(dir / "open.log");
    open.feed("src/a.cpp:12:3: error: no member named 'x'\n" + std::string(64UZ * 1024, '.'));
    CHECK(open.tail_text(1, 1000).ends_with("..."));
    CHECK(open.failures_before(1, 1) == "  1: src/a.cpp:12:3: error: no member named 'x'\n");
}

TEST_CASE("a failure that the head and the gap both have is named once", "[tools][output]") {
    // Failure first: it took two of the few lines a reminder has.
    const lol::test::TempDir dir;
    OutputCapture c(dir / "x.log",
                    OutputCapture::Limits{.head_bytes = 60, .tail_bytes = 60, .tail_lines = 2});
    const std::string_view failure = "src/a.cpp:12:3: error: no member named 'x'\n";
    c.feed(failure);
    for (int i = 0; i < 5000; ++i) { // so many that the first ones were looked at before the end
        c.feed(i == 50 ? failure : i == 60 ? "error: two\n" : "a step of the build\n");
    }
    c.finish();
    CHECK(c.failures_before(2, 20) == std::format("  1: {}  62: error: two\n", failure));
}

TEST_CASE("a place is a path, a line and nothing else", "[tools][output]") {
    using lol::tools::names_place;
    for (const auto* line : {"src/a.cpp:12",
                             "(tests/b.py:40)",
                             "at 'a.js:1:2'",
                             "x: a.b:3",
                             "a.b.c:1",
                             "1:2 \"a.b:3",
                             "error :1:1 a.cpp:7"}) {
        INFO(line);
        CHECK(names_place(line));
    }
    for (const auto* line :
         {"", ":1", "a:1", ".a:1", "a.:1", "a.b", "a.b:", "a.b:x", "a.b c:1", "10:30 a. b:1"}) {
        INFO(line);
        CHECK_FALSE(names_place(line));
    }
    // Each `:1` was read from the line's start: 64 KB took a second, 4 MB more than an hour.
    std::string far = "error ";
    while (far.size() < 4UZ * 1024 * 1024) {
        far += ":1";
    }
    CHECK_FALSE(names_place(far));
}

TEST_CASE("a line that tells of a failure is told from one that only has the word",
          "[tools][output]") {
    using lol::tools::tells_failure;
    for (const std::string_view line : {"src/a.cpp:3:1: error: expected ';'",
                                        "error[E0308]: mismatched types",
                                        "TypeError: x is not a function",
                                        "OSError: [Errno 2]",
                                        "ERROR: relation does not exist",
                                        "FAILED tests/test_a.py::test_x - assert 1 == 2",
                                        "--- FAIL: TestParse (0.00s)",
                                        "10 failed, 3 passed",
                                        "thread 'main' panicked at src/main.rs:4:5",
                                        "a.out: main.c:3: main: Assertion `x' failed.",
                                        "fatal: not a git repository",
                                        "unexpected error",
                                        "npm ERR! code ELIFECYCLE",
                                        "main.o: undefined reference to `f'",
                                        "  ✗ renders the page",
                                        "##[error]Process completed with exit code 1."}) {
        INFO(line);
        CHECK(tells_failure(line));
    }
    for (const std::string_view line : {"[3/9] Building CXX object src/error.cpp.o",
                                        "g++ -Werror -Wfatal-errors -c a.cpp",
                                        "test_error_codes ... ok",
                                        "0 failed, 12 passed",
                                        "12 passed; 0 failed; 0 ignored",
                                        "Failures: 0, Errors: 0",
                                        "failed=0 errors=0",
                                        "Found no errors",
                                        "ok: an expected failure",
                                        "1 xfailed",
                                        "PASS src/errors/failed.test.ts",
                                        "drop pass: patterns under unary"}) {
        INFO(line);
        CHECK_FALSE(tells_failure(line));
    }
}

TEST_CASE("the log of a loop gone wild stops at its limit, and says so", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log", OutputCapture::Limits{.log_bytes = 2UZ << 20U});
    const auto block = [] {
        std::string out;
        for (int i = 0; i < 1000; ++i) {
            out += std::format("line {} {}\n", i, std::string(90, 'x'));
        }
        return out;
    }();
    for (int i = 0; i < 50; ++i) {
        c.feed(block);
    }
    c.feed("the last line\n");
    c.finish();
    CHECK(std::filesystem::file_size(dir / "x.log") < 3UZ << 20U);
    CHECK(c.render().contains("\nthe last line\nthe output's first 2 MB: "));
}

TEST_CASE("a line is new when it is not among the last 256 new ones", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    for (int round = 0; round < 3; ++round) { // 256 lines in turn: known, however often
        for (int i = 0; i < 256; ++i) {
            CHECK(c.feed(std::format("poll {}\n", i)) == (round == 0));
        }
    }
    CHECK(c.feed("one more\n")); // the oldest is forgotten for it
    CHECK(c.feed("poll 0\n"));
    CHECK_FALSE(c.feed("poll 2\n"));
}

TEST_CASE("ANSI escapes are stripped and carriage-return redraws collapse", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed("\x1b[31mred\x1b[0m\n");
    c.feed("progress 10%\rprogress 50%\rprogress 100%\n");
    c.feed("\x1b]0;title\x07"
           "after osc\n");
    c.feed("crlf\r\nbell\x07 gone\n");
    c.finish();
    CHECK(c.render() == "red\nprogress 100%\nafter osc\ncrlf\nbell gone");
}

TEST_CASE("escape sequences split across chunks are still stripped", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed("a\x1b[");
    c.feed("1;3");
    c.feed("2mb\n");
    c.finish();
    CHECK(c.render() == "ab");
}

TEST_CASE("binary output is reported by size", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed(std::string("PNG\0\0\x01\x02", 7));
    c.feed("more");
    c.finish();
    CHECK(c.binary());
    CHECK(c.render() == "[binary output, 11 bytes]");
    // Failure first: the log that a job in the background has from its first byte stayed open for
    // as long as the job is kept.
    const auto before = lol::test::open_descriptors(::getpid());
    OutputCapture job(dir / "job.log", {.always_spill = true});
    job.feed("text first\n");
    CHECK(lol::test::open_descriptors(::getpid()) == before + 1);
    job.feed(std::string("\0\1\2", 3));
    job.finish();
    CHECK(job.binary());
    CHECK(lol::test::open_descriptors(::getpid()) == before);
}

TEST_CASE("a repeated line is not new output; a new one is", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    CHECK(c.feed("waiting\n"));
    CHECK_FALSE(c.feed("waiting\n"));
    CHECK_FALSE(c.feed("waiting\nwaiting\n"));
    CHECK(c.feed("partial line without newline")); // a line still being written is progress
    CHECK(c.feed(" done\n"));
}

TEST_CASE("a repeated line written in two chunks is not new output", "[tools][output]") {
    // `waiting` then its newline, flushed apart: each `waiting` looked like a growing line, so a
    // command that only repeats itself was never silent.
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    CHECK(c.feed("waiting"));
    CHECK(c.feed("\n"));
    for (int i = 0; i < 5; ++i) {
        CHECK_FALSE(c.feed("waiting"));
        CHECK_FALSE(c.feed("\n"));
    }
    CHECK(c.feed("waiting longer")); // past the line it repeated: new
    CHECK(c.feed("\n"));
}

TEST_CASE("progress dots on an unfinished line are new output", "[tools][output]") {
    // rspec and minitest print one dot per test and no newline until the end
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    CHECK(c.feed("Running: "));
    for (int i = 0; i < 30; ++i) {
        CHECK(c.feed("."));
    }
    c.finish();
    CHECK(c.render() == "Running: " + std::string(30, '.'));
}

TEST_CASE("a backspace spinner only overwrites: not new output", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    CHECK(c.feed("working |\b"));
    for (int i = 0; i < 8; ++i) {
        CHECK_FALSE(c.feed("/\b"));
        CHECK_FALSE(c.feed("-\b"));
        CHECK_FALSE(c.feed("\\\b"));
        CHECK_FALSE(c.feed("|\b"));
    }
    CHECK(c.feed(" done\n")); // writing past the spinner is
    CHECK(c.render() == "working  done");
}

TEST_CASE("a FIFO at the spill path is reported, not waited on", "[tools][output]") {
    lol::test::TempDir dir;
    REQUIRE(::mkfifo((dir / "x.log").c_str(), 0600) == 0);
    OutputCapture c(dir / "x.log", OutputCapture::Limits{.always_spill = true});
    c.feed("one\n");
    c.finish();
    CHECK_FALSE(c.spill_error().empty());
}

TEST_CASE("a newline-free line over 64 KiB stays one line in the spill", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    const std::string json = "{\"k\":\"" + std::string(200'000, 'v') + "\"}";
    for (std::size_t at = 0; at < json.size(); at += 3000) {
        c.feed(std::string_view(json).substr(at, 3000));
    }
    c.feed("\nnext\n");
    c.finish();
    CHECK(slurp(dir, "x.log") == json + "\nnext\n");
    CHECK(c.render().find("[line cut]") != std::string::npos);
    CHECK(c.render().find("next") != std::string::npos);
}

TEST_CASE("a huge line is cut in RAM and kept whole on disk", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed(std::string(10'000, 'x') + "\n");
    c.finish();
    CHECK(c.truncated());
    CHECK(c.render().find("[line cut]") != std::string::npos);
    CHECK(slurp(dir, "x.log").size() == 10'001);
}

TEST_CASE("a changing carriage-return progress line is new output; a repeated one is not",
          "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    CHECK(c.feed("downloading 10%\r"));
    CHECK(c.feed("downloading 20%\r"));
    CHECK_FALSE(c.feed("downloading 20%\r")); // the same redraw again: still silence
    CHECK(c.feed("downloading 30%\r"));
}

TEST_CASE("start_spill writes what was held so far, and the rest follows", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "promoted.log");
    c.feed("one\ntwo\n");
    CHECK_FALSE(c.spilled()); // small output: no log yet
    c.start_spill();
    REQUIRE(c.spilled());
    c.feed("three\n");
    c.finish();
    CHECK(slurp(dir, "promoted.log") == "one\ntwo\nthree\n");
}

TEST_CASE("always_spill logs from the first byte", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "bg.log", OutputCapture::Limits{.always_spill = true});
    c.feed("one\n");
    c.finish();
    CHECK(slurp(dir, "bg.log") == "one\n");
    CHECK_FALSE(c.truncated());
}

TEST_CASE("tail_text shows the end of a line that is still being written, however long",
          "[tools][output][cut]") {
    // Failure first: a line without its end goes to the log in pieces of 64 KB, and only what came
    // behind the last piece was shown: it began inside of a key, or there was nothing yet.
    const std::vector<std::string> keys{std::string(lol::test::kFakeKey), lol::test::long_key()};
    const lol::config::Scrubber scrubber{keys};
    constexpr std::size_t kPiece = 64UZ * 1024;
    for (const auto& key : keys) {
        for (const std::size_t behind : {0UZ, 500UZ, 2990UZ}) { // of the 3,000 bytes shown
            CAPTURE(key.size(), behind);
            const lol::test::TempDir dir;
            OutputCapture c(dir / "x.log");
            c.scrub_with([&scrubber] { return &scrubber; });
            c.feed("first\n" + std::string(kPiece - (key.size() / 2), '.'));
            c.feed(key + std::string(behind, '-'));
            const auto shown = c.tail_text(20, 3000);
            INFO(shown);
            const auto clean = scrubber.scrub(shown);
            CHECK_FALSE(lol::test::holds_part_of_key(clean));
            CHECK_FALSE(lol::test::holds_edge_of_long_key(clean));
            CHECK(shown.ends_with(behind > 0 ? "-" : shown.contains(key) ? key : "»"));
            CHECK(shown.size() >= std::min(behind, 2000UZ));
        }
    }
}

TEST_CASE("tail_text cuts the newest line with what those above it say of a key",
          "[tools][output][cut]") {
    // Failure first: a line longer than what is shown was cut by itself, and the header of the
    // private key, whose body is not wrapped, stood in the line above.
    for (const bool ends : {false, true}) {
        const lol::test::TempDir dir;
        OutputCapture c(dir / "x.log");
        c.feed(std::format("first\n{}\n{}{}",
                           lol::test::kPemBegin,
                           lol::test::pem_letters(1600),
                           ends ? "\n" : ""));
        for (const std::size_t bytes : {60UZ, 500UZ, 1500UZ, 3000UZ}) {
            CAPTURE(ends, bytes);
            CHECK_FALSE(lol::test::holds_part_of_pem(
                lol::config::scrubbed(c.tail_text(5, bytes), nullptr)));
        }
    }
}

TEST_CASE("a private key in short pieces that starts in the head has none of them in the tail",
          "[tools][output][cut]") {
    // Failure first: such a key is known by its END line, which was not there yet as the head
    // ended. So its header stayed there, and nobody knew the pieces that the tail began with.
    const auto key = lol::test::der_keys(lol::test::der_seeds().front()).at(3);
    REQUIRE(key.kind == "PKCS#1");
    const OutputCapture::Limits limits;
    const auto fill = [](std::size_t bytes) {
        std::string out;
        while (out.size() < bytes) {
            out += std::string(99, '.') + "\n";
        }
        return out;
    };
    for (const auto& [open, close] : {std::pair{"\"", "\""}, std::pair{"R\"pem(", ")pem\""}}) {
        std::vector<std::string> pieces;
        auto source = std::format("k = {}{}{}\n", open, key.begin(), close);
        for (std::size_t at = 0; at < key.letters.size(); at += 8) {
            pieces.push_back(std::format("{}{}{}", open, key.letters.substr(at, 8), close));
            source += pieces.back() + "\n";
        }
        source += std::format("{}{}{};\n", open, key.end(), close);
        const auto above = fill(limits.head_bytes - 400);
        const auto text = above + source + fill(limits.tail_bytes - (source.size() / 2)) + "last\n";
        for (const std::size_t chunk : {text.size(), 4096UZ, 100UZ}) {
            CAPTURE(open, chunk);
            const lol::test::TempDir dir;
            OutputCapture c(dir / "x.log");
            for (std::size_t at = 0; at < text.size(); at += chunk) {
                c.feed(std::string_view(text).substr(at, chunk));
            }
            c.finish();
            for (const auto& out : {c.render(), c.tail_text(400, 40'000)}) {
                const auto shown = lol::config::scrubbed(out, nullptr);
                INFO(shown);
                CHECK(shown.contains("last"));
                CHECK(std::ranges::none_of(
                    pieces, [&](const std::string& piece) { return shown.contains(piece); }));
            }
            // The key's first line is the first that is left out, and with the lines that are shown
            // each is counted: all but the note and the log's path.
            const auto shown = std::ranges::count(c.render(), '\n') + 1 - 2;
            CHECK(c.render().contains(std::format("… {} lines elided (from line {} of the log)",
                                                  std::ranges::count(text, '\n') - shown,
                                                  std::ranges::count(above, '\n') + 1)));
        }
    }
}

TEST_CASE("the failures of a gap have no line of a key that goes over several",
          "[tools][output][cut]") {
    // Failure first: the line stood there without the rest of the key, so nobody knew it.
    const auto key = lol::test::der_keys(lol::test::der_seeds().back()).front();
    std::string source = "k = \"" + key.begin() + "\"\n";
    std::string configured;
    for (std::size_t at = 0; at < key.letters.size(); at += 8) {
        const auto part = key.letters.substr(at, 8);
        source += std::format("\"{}\" // src/a.cpp:3: error: no\n", part);
        configured += std::format("{}error: {}", configured.empty() ? "" : "\n", part);
    }
    source += "\"" + key.end() + "\";\n";
    const lol::config::Scrubber known{
        std::vector<std::string>{configured, std::string(lol::test::kFakeKey)}};
    // One that stands within its line is known there, and what went wrong with it is shown.
    const auto other = std::format("error: {} was refused\n", lol::test::kFakeKey);
    // Failure first: a line that the tail let go of before the key's last one came was among them,
    // as nobody knew it then.
    std::vector<std::size_t> places{6000, 40'000}; // over the head's end, and behind it
    for (std::size_t above = 38'800; above < 39'600; above += 100) {
        places.push_back(above); // over where the lines let go are looked at the first time
    }
    for (const auto& [keys, tail_lines] : {std::pair{source, 500UZ},
                                           std::pair{source, 1UZ},
                                           std::pair{configured + "\n", 500UZ},
                                           std::pair{configured + "\n", 1UZ}}) {
        for (const auto above : places) {
            CAPTURE(keys, above, tail_lines);
            const lol::test::TempDir dir;
            OutputCapture c(dir / "x.log", {.tail_lines = tail_lines});
            c.scrub_with([&known] { return &known; });
            const auto text = lol::test::plain_lines(above) + "fatal: before\n" + keys + other +
                              lol::test::plain_lines(40'000);
            for (std::size_t at = 0; at < text.size();) { // all at once, or each line by itself
                const auto end = tail_lines == 1 ? text.find('\n', at) + 1 : text.size();
                c.feed(std::string_view(text).substr(at, end - at));
                at = end;
            }
            c.finish();
            for (const auto& out : {c.render(true), c.failures_before(20, 5)}) {
                INFO(out);
                CHECK(out.contains("fatal: before\n"));
                CHECK(out.contains(": " + other));
                CHECK_FALSE(out.contains("src/a.cpp:3"));
                CHECK_FALSE(out.contains(": error: " + key.letters.substr(0, 8)));
            }
        }
    }
}

TEST_CASE("a configured key within its line that shares letters with a guess is shown to nobody",
          "[tools][output][cut]") {
    // Failure first: the failure named of the gap had a mark for the guess, and the rest of the key
    // beside it.
    const auto letters = lol::test::pem_letters(64);
    const lol::config::Scrubber known{std::vector<std::string>{"db-pass-" + letters.substr(0, 12),
                                                               letters.substr(52) + "-prod-eu"}};
    const lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.scrub_with([&known] { return &known; });
    c.feed(std::format("{0}{1}\nerror: db-pass-{2}-prod-eu was refused\n{0}",
                       lol::test::plain_lines(40'000),
                       lol::test::kPemBegin,
                       letters));
    c.finish();
    for (const auto& out : {c.render(true), c.failures_before(20, 5)}) {
        INFO(out);
        CHECK(out.contains(std::format(": error: {} was refused\n", lol::config::kRedacted)));
    }
}

TEST_CASE("the failures of a gap are the same ones however an output came in", "[tools][output]") {
    // They are looked at in parts, once a key's length has come behind them.
    std::string text;
    for (int i = 0; i < 9000; ++i) {
        text += i % 700 == 650   ? std::format("src/a.cpp:{}: error: no such thing\n", i)
                : i % 900 == 850 ? std::format("error: step {} failed\n", i)
                                 : std::format("step {} of the build is done\n", i);
    }
    const lol::test::TempDir dir;
    const auto fed = [&](std::size_t chunk) {
        OutputCapture c(dir / "x.log");
        for (std::size_t at = 0; at < text.size(); at += chunk) {
            c.feed(std::string_view(text).substr(at, chunk));
        }
        c.finish();
        return std::pair{c.render(true), c.failures_before(20, 40)};
    };
    const auto all = fed(text.size());
    CHECK(all.first.contains("\n  651: src/a.cpp:650: error: no such thing\n"));
    CHECK(all.first.contains("\n  7651: src/a.cpp:7650: error: no such thing\n"));
    CHECK(all.second.contains("  851: error: step 850 failed\n"));
    for (const std::size_t chunk : {29UZ, 4096UZ, 50'000UZ}) {
        CAPTURE(chunk);
        CHECK(fed(chunk) == all);
    }
}

TEST_CASE("a line that a key goes on in is known at each of its letters", "[tools][output]") {
    // Failure first: without its break it was one only once it had all its letters.
    const std::string_view key = lol::test::kWideKey;
    const auto second = key.find('\n') + 1;
    const lol::config::Scrubber known{std::vector<std::string>{std::string(key)}};
    const auto in_key = [&](std::string_view text) {
        const lol::test::TempDir dir;
        OutputCapture c(dir / "o.log");
        c.scrub_with([&known] { return &known; });
        c.feed(text);
        return c.in_key();
    };
    for (auto size = second + 1; size <= key.size(); ++size) {
        CAPTURE(size);
        CHECK(in_key("a step\n" + std::string(key.substr(0, size))));
    }
    // Not where only its first line says so: what a prompt ends in may be its first letter.
    CHECK_FALSE(in_key("a step\nyour name: o"));
    CHECK_FALSE(in_key("one-1111-of-it\nyour name: "));
}

TEST_CASE("a key that ends on a line without its break yet is known in what is shown",
          "[tools][output][cut]") {
    // Failure first: all of the key had come, but its last line was looked at by itself. So the
    // failures of the gap had its first one, and the tail those between.
    const std::vector<std::string> lines{
        "error: one-of-the-key", "two-of-the-key", "end-of-the-key"};
    const lol::config::Scrubber known{
        std::vector<std::string>{lines[0] + "\n" + lines[1] + "\n" + lines[2]}};
    const std::string far(70'000, '.'); // so long that what is held of the line is its two ends
    for (const std::size_t kept : {1UZ, 2UZ, 3UZ}) {
        for (const auto* above : {"", "fatal: before\n"}) {
            for (const std::string& behind : {std::string(), std::string(" (more)"), " " + far}) {
                CAPTURE(kept, above, behind.size());
                const lol::test::TempDir dir;
                OutputCapture c(dir / "x.log", {.head_bytes = 20, .tail_lines = kept});
                c.scrub_with([&known] { return &known; });
                c.feed(std::string("a step of the build\n") + above);
                c.feed(lines[0] + "\n");
                c.feed(lines[1] + "\n");
                c.feed(lines[2] + behind);
                for (const auto& out : {c.render(),
                                        c.render(true),
                                        c.failures_before(0, 20),
                                        c.failures_before(1, 20)}) {
                    const auto shown = lol::config::scrubbed(out, &known);
                    INFO(shown);
                    CHECK(std::ranges::none_of(
                        lines, [&](const std::string& line) { return shown.contains(line); }));
                }
                CHECK(c.render().contains(behind.empty() ? "a step" : behind.substr(0, 7)));
                CHECK(c.failures_before(0, 20).contains("fatal: before") == (*above != '\0'));
            }
        }
    }
}

TEST_CASE("a line is cut in memory with the key that goes on in it from the lines around it",
          "[tools][output][cut][slow]") {
    // Failure first: a line over 4 KB was cut by itself, through a key that starts in a line above
    // or ends in one below. What stayed of that was one to nobody any more.
    const auto letters = [](std::size_t n, unsigned seed) {
        std::minstd_rand next(seed); // NOLINT(bugprone-random-generator-seed): the same each time
        std::string out;
        while (out.size() < n) {
            out += "abcdefghijkmnpqrstuvwxyz"[(next() >> 4U) % 24];
        }
        return out;
    };
    const std::string first = "error: " + letters(20, 1);
    const std::string last = letters(20, 2);

    struct Case {
        std::string_view name;
        std::string before; // on the key's first line
        std::string key;
        std::string behind; // on its last one
    };

    std::vector<Case> cases;
    // The last: longer than what a line is broken at that no key goes on in.
    for (const std::size_t size : {3000UZ, 3500UZ, 5000UZ, 12'000UZ, 70'000UZ}) {
        const auto wide = letters(size, 3);
        const auto pad = std::string(5000, '.');
        cases.push_back({"its last line is long, much behind it",
                         "",
                         first + "\n" + wide,
                         std::string(150'000, '.')});
        cases.push_back({"its first line is long", "", wide + "\n" + last, ""});
        if (size == 70'000) { // enough: a run of these takes a while
            continue;
        }
        cases.push_back({"its last line is long", "", first + "\n" + wide, ""});
        cases.push_back({"and more is behind it", "", first + "\n" + wide, " " + pad});
        cases.push_back({"and more is in front of it", pad + " ", wide + "\n" + last, ""});
        cases.push_back({"and very much", std::string(150'000, '.'), wide + "\n" + last, ""});
        cases.push_back({"one between is long", "", first + "\n" + wide + "\n" + last, ""});
        cases.push_back({"two are", "", wide + "\n" + letters(size, 4), ""});
    }
    for (const auto& [name, before, key, behind] : cases) {
        const lol::config::Scrubber known{std::vector<std::string>{key}};
        // Nobody may see eight letters of it in a row.
        std::unordered_set<std::string_view> parts;
        for (std::size_t i = 0; i + 8 <= key.size(); ++i) {
            if (const auto part = std::string_view(key).substr(i, 8); !part.contains('\n')) {
                parts.insert(part);
            }
        }
        const auto shows = [&parts](std::string_view text) {
            for (std::size_t i = 0; i + 8 <= text.size(); ++i) {
                if (parts.contains(text.substr(i, 8))) {
                    return true;
                }
            }
            return false;
        };
        // The usual tail, and one that has all the lines of the key.
        const std::size_t usual = 20UZ * 1024;
        for (const auto& [kept, bytes] :
             {std::pair{1UZ, usual}, {2UZ, usual}, {500UZ, 300'000UZ}}) {
            for (const bool ends : {false, true}) {
                CAPTURE(name, key.size(), kept, ends);
                const lol::test::TempDir dir;
                OutputCapture c(dir / "x.log",
                                {.head_bytes = 20, .tail_bytes = bytes, .tail_lines = kept});
                c.scrub_with([&known] { return &known; });
                const auto text = "a step\n" + before + key + behind + (ends ? "\nlast\n" : "");
                const auto chunk = std::max(1000UZ, text.size() / 20);
                for (std::size_t at = 0; at < text.size(); at += chunk) {
                    c.feed(std::string_view(text).substr(at, chunk));
                }
                for (const auto& out : {c.render(),
                                        c.render(true),
                                        c.failures_before(0, 20),
                                        c.tail_text(20, 3000),
                                        c.tail_text(20, 40'000)}) {
                    CHECK_FALSE(shows(lol::config::scrubbed(out, &known)));
                }
                CHECK(c.render().starts_with("a step\n"));
                CHECK(c.render().contains("\nlast") == ends);
            }
        }
    }
}

TEST_CASE("a private key's header is seen where a long line is let go of in its middle",
          "[tools][output][cut]") {
    // Failure first: it was looked for in both parts of the line, each by itself.
    const auto key = lol::test::der_keys(lol::test::der_seeds().back()).at(3);
    REQUIRE(key.letters.size() > 1500);
    const auto rest =
        key.begin() + " " + key.letters.substr(0, 1500) + "\n" + key.letters.substr(1500) + "\n";
    for (std::size_t in = 0; in <= key.begin().size(); ++in) { // so much of it in the first part
        const lol::test::TempDir dir;
        OutputCapture c(dir / "x.log");
        c.feed(std::string(65'536 - in, '.') + rest + key.end() + "\nlast\n");
        for (const auto& out : {c.render(), c.render(true), c.tail_text(20, 4000)}) {
            const auto shown = lol::config::scrubbed(out, nullptr);
            CAPTURE(in);
            CHECK(shown.contains("last"));
            CHECK_FALSE(shown.contains(key.letters.substr(1400, 64)));
            CHECK_FALSE(shown.contains(key.letters.substr(1500, 64)));
        }
    }
}

TEST_CASE("a long line that is printed for ever is no news", "[tools][output]") {
    // Failure first: one of over 4 KB was not known again while it was not finished yet, so what
    // ends a silent command never came.
    for (const std::size_t size : {3000UZ, 10'000UZ, 60'000UZ}) {
        const lol::test::TempDir dir;
        OutputCapture c(dir / "x.log");
        const auto line = std::string(size, 'x') + "\n";
        std::string loop;
        for (int i = 0; i < 50; ++i) {
            loop += line;
        }
        int news = 0;
        for (std::size_t at = 0; at < loop.size(); at += 4096) {
            news += c.feed(std::string_view(loop).substr(at, 4096)) && at > line.size() ? 1 : 0;
        }
        CAPTURE(size);
        CHECK(news == 0);
        CHECK(c.feed("another\n"));
    }
}

TEST_CASE("no failure is named that is among the last lines", "[tools][output]") {
    // Failure first: one that the tail had let go of was, where more lines were asked for than that
    // holds.
    const lol::test::TempDir dir;
    OutputCapture c(dir / "x.log", {.head_bytes = 60, .tail_lines = 1});
    for (int i = 1; i <= 30; ++i) {
        c.feed(i == 10 ? "error: soon\n" : i == 27 ? "error: late\n" : std::format("step {}\n", i));
    }
    c.finish();
    CHECK(c.tail_text(5, 3000).contains("error: late"));
    CHECK(c.failures_before(5, 9) == "  10: error: soon\n");
    CHECK(c.failures_before(3, 9) == "  10: error: soon\n  27: error: late\n");
    CHECK(c.failures_before(999, 9).empty());
}

TEST_CASE("the last lines go no further back than a key is known", "[tools][output][cut]") {
    // Failure first: asked for more, they began behind the start of a key that was let go of.
    const auto letters = lol::test::pem_letters(40'000);
    const auto fill = [](std::string_view with, std::size_t bytes) {
        std::string out;
        while (out.size() < bytes) {
            out += with;
        }
        return out;
    };
    const auto check = [&](const std::string& key, const auto& text_of) {
        const lol::config::Scrubber known{std::vector<std::string>{key}};
        const auto text = text_of(lol::config::longest_secret(&known));
        const lol::test::TempDir dir;
        OutputCapture c(dir / "x.log");
        c.scrub_with([&known] { return &known; });
        c.feed(text);
        for (const std::size_t bytes : {1000UZ, 3000UZ, 8192UZ, 40'000UZ, 200'000UZ}) {
            CAPTURE(key.size(), text.size() - text.find(key), bytes);
            const auto last = lol::config::scrubbed(c.tail_text(5000, bytes), &known);
            CHECK_FALSE(last.empty());
            bool shown = false;
            for (std::size_t at = 0; at + 8 <= key.size(); at += 8) {
                shown = shown || last.contains(std::string_view(key).substr(at, 8));
            }
            CHECK_FALSE(shown);
        }
    };
    SECTION("in a line that is not finished, of which a piece was let go of") {
        for (const std::size_t size : {64UZ, 40'000UZ}) {
            for (const std::size_t part : {0UZ, 1UZ, 2UZ}) {
                check(letters.substr(0, size), [&](std::size_t longest) {
                    // The key ends so far in front of where the line is broken.
                    const auto behind =
                        std::array{3000UZ, 6000UZ, 4096 + longest - size / 2}.at(part);
                    const auto most = std::max(65'536UZ, 2 * (longest + 4096));
                    return fill(".", most - size - behind) + letters.substr(0, size) +
                           fill(".", behind);
                });
            }
        }
    }
    SECTION("in lines that were let go of") {
        std::string key;
        for (std::size_t at = 0; at < 4000; at += 50) {
            key += (at == 0 ? "" : "\n") + letters.substr(at, 50);
        }
        for (std::size_t more = 0; more < 12'000; more += 1000) {
            check(key, [&](std::size_t longest) {
                return fill("a step of the build\n", 150'000) + key + "\n" +
                       fill("a step of the build\n", 2 * longest + 4000 + more);
            });
        }
    }
}

TEST_CASE("a private key's header that is only named costs an output no failure",
          "[tools][output][cut]") {
    // Failure first: the names of the tests behind it, or of the requests, were taken for the key.
    // So the digest named one failure of six, and head and tail ended at the header and behind the
    // last name.
    const lol::test::TempDir dir;
    const auto fed = [&dir](const std::string& text) {
        OutputCapture c(dir / "x.log", {.fresh_log = true});
        c.feed(text);
        c.finish();
        return c;
    };
    const auto tests = lol::test::log_of_pem_tests();
    const auto steps = lol::test::plain_lines(40'000);
    SECTION("in the gap") {
        const auto c = fed(steps + tests + steps);
        for (const auto& out : {c.render(true), c.failures_before(20, 20)}) {
            INFO(out);
            for (const auto line : lol::test::kPemFailures) {
                CHECK(out.contains(line));
            }
        }
    }
    // Whole lines, as many as there is room for: 6 KB, and 500 lines or 20 KB.
    const auto head_of = [](const std::string& text) {
        return text.substr(0, text.rfind('\n', 6143) + 1);
    };
    const auto tail_of = [](const std::string& text) {
        auto at = text.size();
        for (int lines = 0; lines < 500; ++lines) {
            const auto start = text.rfind('\n', at - 2) + 1;
            if (text.size() - start > 20'480) {
                break;
            }
            at = start;
        }
        return text.substr(at);
    };
    SECTION("over the end of the head, and of the tail") {
        for (std::size_t in = 0; in < tests.size(); in += 40) {
            CAPTURE(in);
            const auto text = steps.substr(0, 6144 - in) + "\n" + tests + steps;
            CHECK(fed(text).render().starts_with(head_of(text) + "… "));
            auto lines = steps + tests;
            for (std::size_t n = 0; n < 500 - in / 40; ++n) {
                lines += "a step\n";
            }
            const auto shown = fed(lines).render();
            for (const auto line : lol::test::kPemFailures) {
                CHECK(shown.contains(line) == tail_of(lines).contains(line));
            }
            CHECK(std::ranges::count(shown, '\n') ==
                  std::ranges::count(head_of(lines) + tail_of(lines), '\n') + 1);
        }
    }
    SECTION("in front of 900 requests") {
        const auto text = lol::test::log_of_requests(900);
        const auto c = fed(text);
        const auto shown = c.render(true);
        INFO(shown);
        CHECK(shown.starts_with(head_of(text) + "… "));
        CHECK(shown.contains("…\n" + tail_of(text)));
        CHECK(shown.contains(" error: timeout talking to db\n  "));
        const auto last = text.substr(0, text.size() - 1);
        CHECK(last.ends_with("\n" + c.tail_text(20, 3000)));
        CHECK(std::ranges::count(c.tail_text(20, 3000), '\n') == 19);
        CHECK(std::ranges::count(c.failures_before(20, 5), '\n') == 5);
        const auto few = lol::test::log_of_requests(200); // the header is near the last lines
        CHECK(fed(few).tail_text(2, 3000) ==
              "req=Aq1198Zk7PdWm3XtLb9 error: timeout talking to db\n"
              "req=Aq1199Zk7PdWm3XtLb9 error: timeout talking to db");
    }
    SECTION("the end of a line that may be a key's is not shown") {
        const auto body = lol::test::pem_body(1600, 64, "error: ");
        const auto text = steps + std::string(lol::test::kPemBegin) + "\n" + body;
        for (const std::size_t behind : {40'000UZ, 20'000UZ}) {
            const auto c = fed(text + "fatal: no END line\n" + lol::test::plain_lines(behind));
            for (const auto& out : {c.render(true), c.failures_before(20, 20)}) {
                INFO(out);
                CHECK(out.contains("error: " + std::string(lol::config::kRedacted)));
                CHECK(out.contains("fatal: no END line"));
                CHECK_FALSE(lol::test::holds_part_of_pem(out));
            }
        }
    }
}

TEST_CASE("whatever is shown of an output has no part of a key that goes over its lines",
          "[tools][output][cut][slow]") {
    // What a command's result, its reminder and its digest of failures show, scrubbed again as it
    // is stored and sent: wherever the key stands to the head, the 500 lines, a cut line and the
    // end, however it came in, and with a failure on its lines.
    constexpr int kOutputs = 120;
    std::minstd_rand next(12); // NOLINT(bugprone-random-generator-seed): the same ones each time
    const auto any = [&next](std::size_t n) { return (next() >> 4U) % n; };
    const std::vector<std::string> notes{
        "", " // error: bad", " // src/a.cpp:3: error: no", " // warning: unused"};
    const auto filler = [&any](std::size_t bytes) {
        const auto width = std::array{3UZ, 40UZ, 200UZ, 5000UZ}.at(any(4));
        std::string out;
        while (out.size() < bytes) {
            const auto row = any(12) == 0 ? "error: step failed" : "a step of the build is done ";
            out += row + std::string(width, '.') + "\n";
        }
        return out;
    };
    // Where what is shown of a text would end and go on if there were no key in it.
    const OutputCapture::Limits limits;
    const auto edges_of = [&limits](std::string_view text) {
        auto tail = text.size();
        for (std::size_t lines = 0; lines < limits.tail_lines && tail > 0; ++lines) {
            const auto start = text.substr(0, tail - 1).rfind('\n') + 1; // npos + 1: 0
            if (text.size() - start > limits.tail_bytes) {
                break;
            }
            tail = start;
        }
        return std::pair{limits.head_bytes, tail};
    };
    int over_edge = 0; // of the outputs: the key goes over the head's end, or the tail's start
    for (int n = 0; n < kOutputs; ++n) {
        std::string seed(32, '\0');
        std::ranges::generate(seed, [&] { return static_cast<char>(any(256)); });
        const auto kind = any(9);
        const bool brief = kind == 8; // of one to three lines, as `head` shows them: no END line
        const auto key = brief ? lol::test::short_der_keys(seed).at(any(7))
                               : lol::test::der_keys(seed).at(any(6));
        const bool behind = kind == 6 || kind == 7; // each line has more behind the letters
        const bool ends = !brief && ((kind != 2 && kind != 3 && !behind) || any(3) != 0);
        const auto width = kind == 3 || brief ? 64
                           : ends && behind   ? 4 + any(61)
                           : ends             ? 4 + any(12)
                           : behind           ? 48 + any(17)
                                              : 16 + any(40);
        std::vector<std::string> rows;
        std::vector<std::string> parts; // that nobody may see
        for (std::size_t at = 0; at < key.letters.size(); at += width) {
            parts.push_back(key.letters.substr(at, width));
        }
        std::string configured = "none";
        if (kind == 0 || kind == 1 || kind == 5) { // strings of a source, raw ones, all in JSON
            const auto literal = [raw = kind == 1](std::string_view text) {
                return raw ? std::format("R\"pem({})pem\"", text) : std::format("\"{}\"", text);
            };
            const auto note = any(notes.size());
            rows.push_back("k = " + literal(key.begin()));
            for (const auto& part : parts) {
                rows.push_back(literal(part) + (any(3) == 0 ? notes.at(note) : ""));
            }
            rows.push_back(literal(key.end()) + ";");
        } else if (kind == 4) { // a configured one
            parts.resize(std::min(parts.size(), 3 + any(12)));
            if (any(3) == 0) {
                for (int i = 0; i < 700; ++i) {
                    parts.push_back(std::format("{}-{}", i, any(100'000)));
                }
            }
            // With lines that are cut in memory, where it has few.
            const bool wide = any(3) == 0 && parts.size() < 20;
            for (const auto& part : parts) {
                rows.push_back(part + (wide && any(4) == 0 ? std::string(any(9000), 'x') : "") +
                               (any(3) == 0 ? " error: no" : ""));
                configured = (rows.size() == 1 ? "" : configured + "\n") + rows.back();
            }
        } else if (behind) { // an entry of a log each, a line of a page, of a table
            const auto form = any(4);
            const auto entry = [&](const std::string& line) {
                rows.push_back(form == 0 ? std::format(R"({{"level":"error","msg":"{}","ts":{}}})",
                                                       line,
                                                       1'700'000 + rows.size())
                               : form == 1 ? line + "<br>"
                               : form == 2
                                   ? std::format("error: {} (line {})", line, rows.size())
                                   : std::format("| {} | {} | failed |", rows.size(), line));
            };
            entry(key.begin());
            std::ranges::for_each(parts, entry);
            entry(ends ? key.end() : "no more of it");
            if (ends && any(2) == 0) { // a line that is cut in memory
                rows.at(any(rows.size())) += " " + std::string(any(9000), '.');
            }
        } else if (brief) {
            const auto form = any(4);
            const auto entry = [&](const std::string& line) {
                rows.push_back(form == 0   ? line
                               : form == 1 ? "error: " + line
                               : form == 2
                                   ? std::format("error: {} (line {})", line, rows.size())
                                   : std::format(R"({{"level":"error","msg":"{}"}})", line));
            };
            entry(key.begin());
            std::ranges::for_each(parts, entry);
        } else { // as it is, or each line behind the level of a log
            const std::string level = any(2) == 0 ? "error: " : "";
            rows.push_back(level + key.begin());
            for (const auto& part : parts) {
                rows.push_back(level + part);
            }
            rows.push_back(ends ? level + key.end() : "no more of it");
        }
        std::string source;
        for (const auto& row : rows) {
            source += row + "\n";
        }
        if (kind == 5) {
            const auto pad = [&] {
                return std::string(any(4) * any(2500) + any(8) / 7 * 70'000, '-');
            };
            source = pad() + boost::json::serialize(boost::json::value(source)) + pad() + "\n";
        }
        if (kind != 4 && source.size() > lol::config::kLongestSecret) {
            continue; // a part is searched for no more than that: § Limits says so
        }
        // A header that is only named, in front: the failures behind it are not the key's.
        const bool named = any(3) == 0;
        auto log = lol::test::log_of_pem_tests();
        for (const auto line : lol::test::kPemNames) {
            log.append(line).append("\n");
        }
        // Two of three have an edge of what is shown in the key, as near as whole lines come to it.
        const auto edge = any(3);
        const auto in_key = any(source.size());
        const auto above =
            (named ? filler(any(12'000)) + log : "") +
            filler(edge == 0 ? limits.head_bytes - std::min(limits.head_bytes, in_key)
                             : any(any(3) == 0 ? 100'000 : 8000));
        // Or the key ends the output, without a line break.
        const bool open = edge == 2 && any(2) == 0;
        const auto text =
            open ? above + source.substr(0, source.size() - 1)
                 : above + source +
                       filler(edge == 1 ? limits.tail_bytes - std::min(limits.tail_bytes, in_key)
                                        : any(any(3) == 0 ? 100'000 : 24'000)) +
                       (any(3) == 0 ? "half of a li" : "");
        const lol::config::Scrubber known{std::vector<std::string>{configured}};
        if (brief) { // fewer letters are no secret: the end of a curve's name
            std::erase_if(parts, [](const auto& part) { return part.size() < 16; });
        } else if (!ends) { // as much of it as is known in the whole text
            if (behind && key.label.starts_with("OPENSSH")) {
                parts.pop_back(); // it does not say how long it is, so where it ends: § Limits
            }
            std::erase_if(parts,
                          [&, clean = lol::config::scrubbed(text, &known)](const auto& part) {
                              return clean.contains(part) || (behind && part.size() < 48);
                          });
        }
        const auto shows = [&](std::string_view shown) {
            return std::ranges::any_of(parts, [&](const std::string& part) {
                return part.size() >= 4 && shown.contains(part);
            });
        };
        CAPTURE(n, kind, width, key.kind, ends, named);
        REQUIRE_FALSE(shows(lol::config::scrubbed(text, &known)));

        const lol::test::TempDir dir;
        OutputCapture c(dir / "x.log");
        c.scrub_with([&known] { return &known; });
        const auto chunk = std::array{text.size(), 4096UZ, 1UZ + any(300)}.at(any(3));
        for (std::size_t at = 0; at < text.size(); at += chunk) {
            c.feed(std::string_view(text).substr(at, chunk));
        }
        if (any(3) != 0) {
            c.finish();
        }
        if (named) { // no failure is lost to the header, nor the name of a test
            for (const auto line : lol::test::kPemFailures) {
                CHECK(c.render(true).contains(line));
            }
            CHECK(c.render(true).contains(lol::test::kPemNames.at(0)));
            CHECK(c.render(true).contains(lol::test::kPemNames.at(1)));
        }
        const auto [head, tail] = edges_of(text);
        const auto end = above.size() + source.size();
        over_edge += c.truncated() && ((above.size() < head && head < end) ||
                                       (above.size() < tail && tail < end))
                         ? 1
                         : 0;
        // The failures of what is left out show none even before they are scrubbed again.
        const auto failures = c.failures_before(20, 5);
        INFO(failures);
        CHECK_FALSE(shows(failures));
        for (auto out : {c.render(), c.render(true), c.tail_text(20, 3000), failures}) {
            // The log's path has four letters of a key now and then: a random name.
            if (const auto path = out.rfind(dir.path().string()); path != std::string::npos) {
                out.resize(path);
            }
            INFO(out);
            CHECK_FALSE(shows(lol::config::scrubbed(out, &known)));
            CHECK_FALSE(shows(known.scrub(out)));
        }
    }
    CHECK(over_edge > kOutputs / 8);
}

TEST_CASE("tail_text returns the last lines within the byte budget", "[tools][output]") {
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    for (int i = 1; i <= 50; ++i) {
        c.feed(std::format("l{}\n", i));
    }
    c.finish();
    CHECK(c.tail_text(3, 1000) == "l48\nl49\nl50");
    CHECK(c.tail_text(10, 8) == "l49\nl50");
}

TEST_CASE("the spilled log is for its owner only, one from an older lol too", "[tools][output]") {
    lol::test::TempDir dir;
    std::ofstream(dir / "x.log") << "old\n";
    REQUIRE(::chmod((dir / "x.log").c_str(), 0644) == 0);
    for (const auto* name : {"x.log", "new.log"}) {
        std::optional<lol::test::ScopedUmask> mask(std::in_place, 0600); // no owner bits
        OutputCapture c(dir / name, OutputCapture::Limits{.always_spill = true});
        c.feed("secret\n");
        c.finish();
        mask.reset();
        CHECK(slurp(dir, name).ends_with("secret\n"));
        struct stat st{};
        REQUIRE(::stat((dir / name).c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == 0600);
    }
}

TEST_CASE("a long line is cut between characters", "[tools][output]") {
    // a valid line with both cuts inside a three-byte character
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed(std::string(3071, 'a') + "\u20AC" + std::string(3000, 'b') + "\u20AC" +
           std::string(1022, 'c') + "\n");
    c.finish();
    const auto text = c.render();
    CHECK(text.starts_with(std::string(3071, 'a') + " …[line cut]… " + std::string(1022, 'c')));
    CHECK(lol::simd::valid_utf8(text) == text);
}

TEST_CASE("the end of a long line is shown: the error is often there", "[tools][output]") {
    lol::test::TempDir dir;
    for (const std::size_t size : {5'000UZ, 65'536UZ, 200'000UZ}) {
        INFO(size);
        OutputCapture c(dir / std::format("{}.log", size));
        const auto json =
            "{\"log\":\"" + std::string(size, 'v') + "\",\"error\":\"no such table\"}";
        for (std::size_t at = 0; at < json.size(); at += 3000) {
            c.feed(std::string_view(json).substr(at, 3000));
        }
        CHECK(c.render().contains("\"error\":\"no such table\"}")); // still running
        CHECK(c.render().size() < 5'000);
        c.finish();
        CHECK(c.render().starts_with("{\"log\":\"vvv"));
        CHECK(c.render().contains("\"error\":\"no such table\"}"));
        // a reminder has less room than the line needs: its end, never nothing
        CHECK(c.tail_text(5, 60).ends_with("\"error\":\"no such table\"}"));
    }
}

TEST_CASE("an escape sequence cut short hides nothing after it", "[tools][output]") {
    // a program killed while it set the terminal's title, or in the middle of a colour
    lol::test::TempDir dir;
    for (const std::string_view cut : {"\x1b]0;build", "\x1bPq#0", "\x1b[3", "\x1b", "\x1b("}) {
        INFO(cut.substr(1));
        OutputCapture c(dir / "x.log");
        c.feed("one");
        c.feed(cut);
        c.feed("\nerror: it broke\nmake: *** [all] Error 2\n");
        c.finish();
        CHECK(c.render() == "one\nerror: it broke\nmake: *** [all] Error 2");
    }
    OutputCapture next(dir / "x.log"); // an ESC inside a title starts a sequence of its own
    next.feed("\x1b]0;build\x1b[31mred\x1b[0m\n");
    next.finish();
    CHECK(next.render() == "red");
}

TEST_CASE("pictures and other device strings are no text", "[tools][output]") {
    // sixel (DCS), kitty (APC), a private message (PM), and `ESC % G`
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed("a\x1bPq#0;2;0;0;0#0~~@@vv\x1b\\b\x1b_Gf=24;AAAA\x1b\\c\x1b^note\x1b\\d\x1b%Ge\x7f\n");
    c.finish();
    CHECK(c.render() == "abcde");
}

TEST_CASE("a character-set escape leaves no letter behind", "[tools][output]") {
    // tput sgr0 and ncurses programs print ESC ( B: the B is part of the escape
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed("\x1b(Bplain\x1b[0m\x1b)0 text\n");
    c.finish();
    CHECK(c.render() == "plain text");
}

TEST_CASE("a line over 64 KiB never reaches on_line; the lines around it do", "[tools][output]") {
    // A piece of it fakes a line start or end to `^`, `$`, `\A` and `\z` (`READY\z` matched a
    // 64 KiB piece ending in READY while the line went on), and it is never held whole.
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    std::vector<std::string> seen;
    c.on_line([&seen](std::string_view line) { seen.emplace_back(line); });
    c.feed("before\n");
    c.feed(std::string(64UZ * 1024 - 5, 'x') + "READY");
    c.feed(std::string(10, 'y') + "READY\n");
    c.feed("after\n");
    c.finish();
    CHECK(seen == std::vector<std::string>{"before", "after"});
}

TEST_CASE("what a program colours anyway reaches the model plain, and the cap counts that",
          "[tools][output]") {
    lol::test::ToolHarness h;
    const auto r =
        h.call(lol::tools::bash_tool(),
               {{"command",
                 "printf '\\033[31mred\\033[0m\\n'; echo plain | grep --color=always plain; "
                 "for i in $(seq 900); do printf '\\033[1;38;5;196m%s\\033[0m\\n' $i; done"}});
    INFO(r.content);
    CHECK(r.content.contains("\nred\nplain\n1\n2\n"));
    CHECK_FALSE(r.content.contains('\x1b'));
    // 900 short lines are 3.5 KB of text and 21 KB with their colours: under the cap, shown whole
    CHECK(r.content.ends_with("\n899\n900"));
    CHECK_FALSE(r.content.contains("elided"));
}
