#include "lol/ui/text.hpp"

#include <catch2/catch_test_macros.hpp>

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

TEST_CASE("ui text: sanitize keeps untrusted text from driving the terminal", "[ui]") {
    CHECK(text::sanitize("ok\x1b]2;pwned\a then \x1b[2J") == "ok then ");
    CHECK(text::sanitize("tab\tand\nnewline") == "tab    and\nnewline");
    CHECK(text::sanitize("bell\a") == "bell�");
    CHECK(text::sanitize("c1 \xc2\x9b") == "c1 �"); // U+009B is a one-byte CSI on some terms
    CHECK(text::sanitize("bad \xff") == "bad �");
    CHECK(text::sanitize("日本") == "日本");
}
