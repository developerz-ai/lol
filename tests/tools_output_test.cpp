#include "lol/simd/utf8.hpp"
#include "lol/tools/output.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using lol::tools::LineEdges;
using lol::tools::OutputCapture;

TEST_CASE("an unwritable spill path is reported, not swallowed", "[tools][output]") {
    OutputCapture c("/proc/lol-cannot-write-here/out.log",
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
    // a valid line whose 4 KiB cut lands inside a three-byte character
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed(std::string(4095, 'a') + "\u20AC\u20AC tail\n");
    c.finish();
    const auto text = c.render();
    CHECK(text.starts_with(std::string(4095, 'a') + " …[line cut]"));
    CHECK(lol::simd::valid_utf8(text) == text);
}

TEST_CASE("a character-set escape leaves no letter behind", "[tools][output]") {
    // tput sgr0 and ncurses programs print ESC ( B: the B is part of the escape
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    c.feed("\x1b(Bplain\x1b[0m\x1b)0 text\n");
    c.finish();
    CHECK(c.render() == "plain text");
}

TEST_CASE("a line over 64 KiB is seen by on_line in pieces, a marker on a seam included",
          "[tools][output]") {
    // Only the first 64 KiB reached the callback: a ready line printed after a long prefix never
    // matched `until`.
    lol::test::TempDir dir;
    for (const std::size_t lead : {std::size_t{100'000}, std::size_t{64 * 1024 - 3}}) {
        OutputCapture c(dir / std::format("{}.log", lead));
        std::vector<std::string> seen;
        c.on_line([&seen](std::string_view line, LineEdges) { seen.emplace_back(line); });
        c.feed(std::string(lead, 'x'));
        c.feed("READY\n");
        c.finish();
        INFO(lead);
        CHECK(std::ranges::any_of(
            seen, [](const std::string& l) { return l.find("READY") != std::string::npos; }));
        for (const auto& l : seen) {
            CHECK(l.size() <= 66UZ * 1024); // a piece, never the whole line held
        }
    }
}

TEST_CASE("a piece of an over-long line says where it sits in the line", "[tools][output]") {
    // A 64 KiB piece ending in READY was handed over as a whole line: `READY$` woke the agent
    // while the line went on.
    lol::test::TempDir dir;
    OutputCapture c(dir / "x.log");
    std::vector<std::pair<std::string, LineEdges>> seen;
    c.on_line([&seen](std::string_view line, LineEdges edges) {
        seen.emplace_back(std::string(line), edges);
    });
    c.feed(std::string(64UZ * 1024 - 5, 'x') + "READY");
    c.feed(std::string(10, 'y') + "\n");
    c.feed("short\n");
    c.finish();
    REQUIRE(seen.size() == 3);
    CHECK(seen[0].first.ends_with("READY"));
    CHECK(seen[0].second.starts);
    CHECK_FALSE(seen[0].second.ends);
    CHECK(seen[1].first.ends_with("READY" + std::string(10, 'y')));
    CHECK_FALSE(seen[1].second.starts);
    CHECK(seen[1].second.ends);
    CHECK(seen[2].first == "short");
    CHECK((seen[2].second.starts && seen[2].second.ends));
}
