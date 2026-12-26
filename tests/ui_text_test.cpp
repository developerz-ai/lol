#include "lol/simd/simd.hpp"
#include "lol/ui/text.hpp"

#include "support/simd_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::ui;

TEST_CASE("ui text: invalid UTF-8 and escapes never break widths", "[ui]") {
    CHECK(text::width("\xff\xfe") == 2);            // each bad byte is one replacement cell
    CHECK(text::width("\xe2\x94") == 2);            // a truncated sequence too
    CHECK(text::width("\x1b[1mbold\x1b[22m") == 4); // SGR is zero-width
    CHECK(text::width("\x1b]2;title\a!") == 1);     // OSC too
    CHECK(text::truncate("", 0).empty());
    CHECK(text::truncate("abc", 0).empty());
}

TEST_CASE("ui text: display width of narrow, wide and combining text", "[ui]") {
    CHECK(text::width("hello") == 5);
    CHECK(text::width("日本語") == 6);
    CHECK(text::width("é") == 1); // e + combining acute
    CHECK(text::width("🚀") == 2);
    CHECK(text::width("● ◐ ✓ ✗ ━ ░ ○ ─ ❯") == 17); // the UI's own glyphs are one column
}

TEST_CASE("ui text: truncate and fit cut to columns with an ellipsis", "[ui]") {
    CHECK(text::truncate("hello world", 20) == "hello world");
    CHECK(text::truncate("hello world", 8) == "hello w…");
    CHECK(text::truncate("hello world", 7) == "hello…"); // no space before the ellipsis
    CHECK(text::truncate("日本語です", 5) == "日本…");
    CHECK(text::width(text::truncate("日本語です", 4)) <= 4);
    CHECK(text::fit("ab", 4) == "ab  ");
    CHECK(text::fit("abcdef", 4) == "abc…");
    CHECK(text::fit_right("ab", 4) == "  ab");
}

TEST_CASE("ui text: wrap is greedy and splits words longer than a line", "[ui]") {
    using V = std::vector<std::string>;
    CHECK(text::wrap("the quick brown fox", 9) == V{"the quick", "brown fox"});
    CHECK(text::wrap("abcdefghij", 4) == V{"abcd", "efgh", "ij"});
    CHECK(text::wrap("a abcdefgh b", 4) == V{"a", "abcd", "efgh", "b"});
    CHECK(text::wrap("", 4) == V{""});
    CHECK(text::wrap("  spaced   out  ", 20) == V{"spaced out"});
}

TEST_CASE("ui text: split_cols wraps like the terminal and keeps escapes", "[ui]") {
    using V = std::vector<std::string>;
    CHECK(text::split_cols("abcdef", 4) == V{"abcd", "ef"});
    CHECK(text::split_cols("\x1b[1mabcd\x1b[0m", 2) == V{"\x1b[1mab", "cd\x1b[0m"});
    CHECK(text::split_cols("日本語", 5) == V{"日本", "語"});
    CHECK(text::split_cols("", 5) == V{""});
}

TEST_CASE("ui text: lines and strip_ansi", "[ui]") {
    using V = std::vector<std::string_view>;
    CHECK(text::lines("a\nb\n") == V{"a", "b"});
    CHECK(text::lines("a\n\nb") == V{"a", "", "b"});
    CHECK(text::lines("").empty());
    CHECK(text::strip_ansi("\x1b[31mred\x1b[39m") == "red");
}

TEST_CASE("ui text: printable keeps colours and nothing else that drives the terminal", "[ui]") {
    CHECK(text::printable("\x1b[1;31mred\x1b[0m \x1b[38:5:9mx\x1b[m") ==
          "\x1b[1;31mred\x1b[0m \x1b[38:5:9mx\x1b[m");
    CHECK(text::printable("a\x1b]52;c;QUJD\ab\x1b[2Jc\x1b[>4md\x1b[?25le\x1b") == "abcde");
    CHECK(text::printable("bell\a") == "bell\uFFFD");
}

TEST_CASE("ui text: open_escape finds a sequence that a chunk cuts", "[ui]") {
    for (const std::string_view whole :
         {"", "plain", "\x1b[31mred", "a\x1b[0m", "\x1b]2;t\a", "\x1b]2;t\x1b\\"}) {
        CHECK(text::open_escape(whole) == whole.size());
    }
    for (const std::string_view cut :
         {"ab\x1b", "ab\x1b[", "ab\x1b[3", "ab\x1b]2;title", "ab\x1b]2;t\x1b"}) {
        CHECK(text::open_escape(cut) == 2);
    }
    CHECK(text::open_escape("\x1b]" + std::string(9000, 'x')) == 9002); // never waits for ever
}

TEST_CASE("ui text: sanitize keeps untrusted text from driving the terminal", "[ui]") {
    CHECK(text::sanitize("ok\x1b]2;pwned\a then \x1b[2J") == "ok then ");
    CHECK(text::sanitize("a\x1b(B\x1b[mb") == "ab"); // `tput sgr0`
    CHECK(text::open_escape("ab\x1b(") == 2);
    CHECK(text::open_escape("ab\x1b(B") == 5);
    CHECK(text::sanitize("tab\tand\nnewline") == "tab    and\nnewline");
    CHECK(text::sanitize("bell\a") == "bell�");
    CHECK(text::sanitize("c1 \xc2\x9b") == "c1 �"); // U+009B is a one-byte CSI on some terms
    CHECK(text::sanitize("bad \xff") == "bad �");
    CHECK(text::sanitize("日本") == "日本");
}

TEST_CASE("ui text: a character that reorders the text around it shows as a mark", "[ui]") {
    // U+202A..202E and U+2066..2069: invisible, and a line then reads other than it is.
    for (const std::string_view c : {"\u202a",
                                     "\u202b",
                                     "\u202c",
                                     "\u202d",
                                     "\u202e",
                                     "\u2066",
                                     "\u2067",
                                     "\u2068",
                                     "\u2069"}) {
        const auto line = "rm " + std::string{c} + "gpj.exe";
        CHECK(text::sanitize(line) == "rm \ufffdgpj.exe");
        CHECK(text::printable("\x1b[31m" + line + "\x1b[0m") == "\x1b[31mrm \ufffdgpj.exe\x1b[0m");
    }
    // Their neighbours stay, and so does right-to-left text with the marks it is written with.
    for (const std::string_view s : {"a\u2029b\u202f\u2065c\u206ad",
                                     "\u200fשלום, עולם\u200e (abc)",
                                     "\u061cمرحبا بالعالم 123"}) {
        CHECK(text::sanitize(s) == s);
        CHECK(text::printable(s) == s);
    }
}

TEST_CASE("ui text: every SIMD implementation sanitizes and measures like the scalar reference",
          "[ui]") {
    std::mt19937 rng(20261215);
    const std::vector<std::string_view> pieces{"plain words ",
                                               "\x1b[1m",
                                               "bold",
                                               "\x1b[22m",
                                               "\t",
                                               "\n",
                                               "日本語",
                                               "é",
                                               "🚀",
                                               "\x7f",
                                               "\xc2\x9b",
                                               "\xff",
                                               "\xe2\x94",
                                               "\x1b]2;t\a",
                                               "a longer run of plain ascii text "};
    std::vector<std::string> inputs;
    for (int round = 0; round < 60; ++round) {
        std::string s;
        const auto n = rng() % 200;
        for (std::size_t i = 0; i < n; ++i) {
            s += pieces[rng() % pieces.size()];
        }
        inputs.push_back(std::move(s));
    }

    struct Out {
        std::string sanitized;
        std::string stripped;
        std::size_t cols;
        bool operator==(const Out&) const = default;
    };

    const auto run = [&] {
        std::vector<Out> out;
        for (const auto& s : inputs) {
            out.push_back({text::sanitize(s), text::strip_ansi(s), text::width(s)});
        }
        return out;
    };
    std::vector<Out> want;
    {
        const lol::test::ScopedImplementation scalar("scalar");
        want = run();
    }
    for (const auto& name : lol::simd::implementations()) {
        INFO(name);
        const lol::test::ScopedImplementation use(name);
        CHECK(run() == want);
    }
}

TEST_CASE("ui text: the code points terminals draw in two cells count two", "[ui]") {
    // Wide (EastAsianWidth.txt) and missed before: coloured circles and squares, trigrams,
    // digrams, hexagrams, the round symbols for fortune.
    for (const char32_t cp : {U'\U0001F7E0',
                              U'\U0001F7EB',
                              U'\U0001F7F0',
                              U'\u2630',
                              U'\u2637',
                              U'\u268A',
                              U'\u268F',
                              U'\u4DC0',
                              U'\u4DFF',
                              U'\U0001F260',
                              U'\U0001F265',
                              U'\U00017000',
                              U'\U0001B000',
                              U'\U0001AFF0'}) {
        INFO(static_cast<std::uint32_t>(cp));
        CHECK(text::codepoint_width(cp) == 2);
    }
    // Neutral, so one cell, though a block around them is wide.
    for (const char32_t cp : {U'\U0001F321', U'\U0001F336', U'\U0001F6C6', U'\u303F'}) {
        INFO(static_cast<std::uint32_t>(cp));
        CHECK(text::codepoint_width(cp) == 1);
    }
    CHECK(text::width("🟢 ok") == 5);
}

TEST_CASE("ui text: a picture of several code points is one character of two columns", "[ui]") {
    // As tmux, kitty, Ghostty, WezTerm, iTerm2 and Windows Terminal draw them.
    for (const std::string_view one :
         {"⚠️", "❤️", "✔️", "1️⃣", "👩‍💻", "🏳️‍🌈", "👍🏽", "🇩🇪", "✅"}) {
        INFO(one);
        CHECK(text::width(one) == 2);
        CHECK(text::width("ab " + std::string{one} + "x") == 6);
    }
    CHECK(text::width("⚠") == 1);        // the sign, not its picture
    CHECK(text::width("a\uFE0F") == 1);  // there is no picture of a letter
    CHECK(text::width("क\u200Dक") == 2); // joined letters are still two
    CHECK(text::width("👩\u200D") == 2); // a chunk of a stream ends here
    // None is cut in two.
    using V = std::vector<std::string>;
    CHECK(text::split_cols("ab⚠️", 3) == V{"ab", "⚠️"});
    CHECK(text::split_cols("👩‍💻👩‍💻", 3) == V{"👩‍💻", "👩‍💻"});
    CHECK(text::first_row("👩‍💻!", 1) == "👩‍💻");
    CHECK(text::truncate("a👩‍💻bc", 3) == "a…");
    // An older terminal counts them otherwise. Where its row ends is not known then, and a word
    // must not end up torn: a real line break.
    CHECK(text::soft_rows(V{"⚠️ careful", "it breaks", "twice"}, 12) ==
          "⚠️ careful\nit breaks   twice");
}

TEST_CASE("ui text: each row of a wrapped line has the attributes it needs", "[ui]") {
    using V = std::vector<std::string>;
    CHECK(text::styled_rows("abcdef", 4) == V{"abcd", "ef"});
    CHECK(text::styled_rows("", 4) == V{""});
    CHECK(text::styled_rows("\x1b[1mabcdef\x1b[0mgh", 4) ==
          V{"\x1b[1mabcd\x1b[0m", "\x1b[0;1mef\x1b[0mgh"});
    CHECK(text::styled_rows("\x1b[1m\x1b[36mabc\x1b[0m", 2) ==
          V{"\x1b[1m\x1b[36mab\x1b[0m", "\x1b[0;1;36mc\x1b[0m"});
}

TEST_CASE("ui text: the rows of a line with many colours cost no more than its text", "[ui]") {
    std::string line; // code: a colour for each word
    for (int i = 0; line.size() < 8'000; ++i) {
        line += std::format("\x1b[3{}mword\x1b[39m ", 1 + i % 6);
    }
    std::size_t bytes = 0;
    const auto rows = text::styled_rows(line, 80);
    for (const auto& row : rows) {
        bytes += row.size();
    }
    CHECK(bytes <= line.size() + rows.size() * 16); // each began with all colours so far
}

TEST_CASE("ui text: a joiner makes one picture of pictures, and of nothing else", "[ui]") {
    for (const std::string_view one : {"👩\u200d💻",
                                       "👩\u200d⚕\ufe0f",
                                       "🐈\u200d⬛",
                                       "❤\ufe0f\u200d🔥",
                                       "🙂\u200d↔\ufe0f",
                                       "🙂\u200d↕\ufe0f",
                                       "👨\u200d👩\u200d👧",
                                       "🏃🏽\u200d♀\ufe0f\u200d➡\ufe0f"}) {
        INFO(one);
        CHECK(text::width(one) == 2);
        CHECK(text::first_row(one, 2) == one);
    }
    CHECK(text::width("👩\u200d界") == 4);
    CHECK(text::width("界\u200d👩") == 4);
    CHECK(text::width("👩\u200d한국") == 6);
    CHECK(text::width("👩\u200da") == 3);
    CHECK(text::split_cols("👩\u200d界", 2).size() == 2);
}

TEST_CASE("ui text: marks of every script are on the character before them", "[ui]") {
    CHECK(text::width("शब्द और क्या स्थिति है अब") == 21);
    CHECK(text::width("தமிழ் எழுத்துக்கள்") == 14);
    CHECK(text::width("กดปุ่มนี้เพื่อเริ่มใหม่") == 14);
    CHECK(text::width("שָׁלוֹם") == 4);
    CHECK(text::width("مُحَمَّد") == 4);
    CHECK(text::width("ᠠ᠋ བོད") == 4);
}

TEST_CASE("ui text: what a carriage return drew over is gone, as on a terminal", "[ui]") {
    CHECK(text::overprinted("a\r\nb\r\n") == "a\nb\n");
    CHECK(text::overprinted("progress 1\rprogress 2\rdone\nnext") == "doneress 2\nnext");
    // What a carriage return did not reach stays, as on the terminal: a diagnostic is not lost.
    CHECK(text::overprinted("ERROR: disk full\rOK\n") == "OKROR: disk full\n");
    // A bar that clears its line (ESC[K) leaves only its last state.
    CHECK(text::overprinted("progress 1\r\x1b[Kprogress 2\r\x1b[Kdone\nnext") == "done\nnext");
    CHECK(text::overprinted("50%\r\x1b[0K9\xc3\xa9") == "9\xc3\xa9");
    CHECK(text::overprinted("\xc3\xa9t\xc3\xa9\rab") == "ab\xc3\xa9"); // characters, not bytes
    // Colours take no column, on either side: one coloured character over the first column.
    CHECK(text::overprinted("\x1b[31mERROR\x1b[0m: disk full\r\x1b[32mO\x1b[0m") ==
          "\x1b[32mO\x1b[0mRROR\x1b[0m: disk full");
    // A long line drawn over with two-byte characters: linear, the rest appended once.
    const std::string wide(std::size_t{1} << 20U, 'a');
    std::string redraw;
    for (int i = 0; i < 1 << 18; ++i) {
        redraw += "\xc3\xa9";
    }
    const auto drawn = text::overprinted(wide + "\r" + redraw);
    CHECK(drawn.size() == redraw.size() + wide.size() - (std::size_t{1} << 18U));
    CHECK(drawn.starts_with("\xc3\xa9\xc3\xa9"));
    CHECK(drawn.ends_with("aa"));
    // Many short redraws over a long line: each touches its own cells, never the rest.
    constexpr std::string_view kSpin = "|/-\\";
    std::string spinner = wide;
    for (std::size_t i = 0; i < 10'000; ++i) {
        spinner += '\r';
        spinner += kSpin.at(i % kSpin.size());
    }
    const auto spun = text::overprinted(spinner);
    CHECK(spun.size() == wide.size());
    CHECK(spun.starts_with("\\a"));
    CHECK(text::overprinted("50%\r100%\r") == "100%");
    CHECK(text::overprinted("plain\ntext") == "plain\ntext");
    CHECK(text::overprinted("") == "");
}

TEST_CASE("ui text: a line of prose breaks between words, its later rows indented", "[ui]") {
    using V = std::vector<std::string>;
    CHECK(text::wrap_line("", 10, 2) == V{""});
    CHECK(text::wrap_line("  a bc", 10, 2) == V{"  a bc"});
    CHECK(text::wrap_line("run `make test` now", 10, 2) == V{"run `make", "  test`", "  now"});
    CHECK(text::wrap_line("see https://example.com/x ok", 10, 0) ==
          V{"see", "https://example.com/x", "ok"}); // whole: the terminal wraps it
    // Escapes take no room and stay with their word.
    CHECK(text::wrap_line("\x1b[32mab\x1b[39m cd ef", 5, 1) == V{"\x1b[32mab\x1b[39m cd", " ef"});
    CHECK(text::wrap_line("a  b", 3, 0) == V{"a", "b"});
    CHECK(text::wrap_line("a b", 0, 4) == V{"a", "    b"}); // no room at all still says everything
}

TEST_CASE("ui text: a path too long for its place loses its front, not its name", "[ui]") {
    constexpr std::string_view kEdit = "edit src/lol/provider/openai_chat.cpp";
    CHECK(text::truncate_path(kEdit, 40) == kEdit);
    CHECK(text::truncate_path(kEdit, 32) == "edit …/provider/openai_chat.cpp");
    CHECK(text::truncate_path(kEdit, 25) == "edit …/openai_chat.cpp");
    CHECK(text::truncate_path(kEdit, 15) == "edit …/openai_…");
    CHECK(text::truncate_path("src/模型/文件.cpp", 11) == "…/文件.cpp");
    CHECK(text::truncate_path("ctest -R engine_mcp_tools", 10) == "ctest -R…"); // no path
    CHECK(text::truncate_path("rm -rf a/b && make all", 12) == "rm -rf a/b…");  // not at the end
    CHECK(text::truncate_path("ls a/very/long/dir/", 8) == "ls a/ve…");
    CHECK(text::truncate_path(kEdit, 0).empty());
}

TEST_CASE("ui text: soft rows are one line for the terminal, a blank between any two words",
          "[ui]") {
    using V = std::vector<std::string>;
    CHECK(text::soft_rows(V{}, 10).empty());
    CHECK(text::soft_rows(V{"one row"}, 10) == "one row"); // the last one is not filled
    CHECK(text::soft_rows(V{"see the", "file"}, 10) == "see the   file");
    CHECK(text::soft_rows(V{"\x1b[1msee\x1b[0m", "日本 a", "b"}, 7) ==
          "\x1b[1msee\x1b[0m    日本 a b");
    // A word the terminal wraps itself: what is left of its last row is filled.
    CHECK(text::soft_rows(V{"see", "https://x.y/abc", "ok"}, 10) ==
          "see       https://x.y/abc     ok");
    CHECK(text::soft_rows(V{"日本日本", "a"}, 5) == "日本日本 a"); // two rows of four columns
    // One that ends in the last column: the blank opens the next row, unless that has its own.
    CHECK(text::soft_rows(V{"0123456789", "ok", "z"}, 10) == "0123456789 ok       z");
    CHECK(text::soft_rows(V{"0123456789", "  ok"}, 10) == "0123456789  ok");
    CHECK(text::soft_rows(V{"0123456789", "012345678", "z"}, 10) == "0123456789 012345678 z");
    // Windows narrower than a character: a blank between the words, whatever they are.
    CHECK(text::soft_rows(V{"a", "b"}, 0) == "a b");
    CHECK(text::soft_rows(V{"日", "b"}, 0) == "日 b");
    CHECK(text::soft_rows(V{"日", "b"}, 1) == "日 b");
    CHECK(text::soft_rows(V{"a", "日", "", "日本", "b"}, 1) == "a 日  日本 b");
    CHECK(text::soft_rows(V{"日", "b", "日"}, 2) == "日 b 日");
    // Read back at the width they were made for, the rows are the ones that went in.
    const auto rows =
        text::wrap_line("run `make test` now, then look at https://example.com/x", 11, 2);
    CHECK(rows.size() > 4);
    auto shown = text::split_cols(text::soft_rows(rows, 12), 12);
    for (auto& row : shown) {
        row.resize(row.find_last_not_of(' ') + 1);
    }
    CHECK(shown ==
          V{"run `make", "  test`", "  now, then", "  look at", "  https://ex", "ample.com/x"});
}
