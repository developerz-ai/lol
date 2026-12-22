#include "lol/ui/pastes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace lol::ui;

TEST_CASE("ui pastes: nothing pasted can drive the terminal, and no text goes with what is dropped",
          "[ui]") {
    CHECK(clean_paste("a\x03\x04\x1a\x7f\x08z") == "az");
    CHECK(clean_paste(std::string{"a\0b", 3}) == "ab");
    CHECK(clean_paste("\x1b[31mred\x1b[0m \x1b[2Jx\x1b[201~y") == "red xy");
    CHECK(clean_paste("\x1b]0;title\x07text\x1b]8;;u\x1b\\link") == "textlink");
    CHECK(clean_paste("\x1b(Bplain") == "plain");
    // Cut or unfinished: only the ESC goes.
    CHECK(clean_paste("\x1b]0;no end\nthe log goes on") == "]0;no end\nthe log goes on");
    CHECK(clean_paste("\x1b[31") == "[31");
    CHECK(clean_paste("end\x1b") == "end");
    CHECK(clean_paste("\xc2\x9b"
                      "2J") == "�2J"); // an 8-bit CSI
    CHECK(clean_paste("caf\xe9 x") == "caf� x");
}

TEST_CASE("ui pastes: every line break is one, and tabs and umlauts stay", "[ui]") {
    CHECK(clean_paste("a\r\nb\rc\nd\r\n") == "a\nb\nc\nd\n");
    CHECK(clean_paste("\tif (x) // größer → 日本") == "\tif (x) // größer → 日本");
    CHECK(clean_paste("").empty());
}

TEST_CASE("ui pastes: only a whole mark of a real paste stands for its text", "[ui]") {
    Pastes pastes;
    const auto mark = pastes.keep("one\ntwo\n");
    CHECK(mark == "[pasted #1: 2 lines]");
    CHECK(pastes.expand("see " + mark + " and " + mark) == "see one\ntwo\n and one\ntwo\n");
    CHECK(pastes.expand("see") == "see");
    CHECK(pastes.expand("see [pasted #1: 2 lines]") == "see [pasted #1: 2 lines]"); // by hand
    const auto cut = mark.substr(0, mark.size() - 1);
    CHECK(pastes.expand(cut) == cut);
    CHECK(pastes.expand("[pasted #9: 2 lines]") == "[pasted #9: 2 lines]");
    // A mark copied off the screen and pasted again is text, so it is not replaced inside a paste.
    CHECK_FALSE(shows_whole("see " + mark));
    const auto second = pastes.keep("about " + mark);
    CHECK(pastes.expand(second) == "about " + mark);
}

TEST_CASE("ui pastes: characters that reorder text are sent as pasted, and never shown", "[ui]") {
    // A translated string: isolates around what is filled in. Losing them would damage the file.
    const std::string line = "welcome = שלום \u2068{ $user }\u2069 日本";
    CHECK(clean_paste(line) == line);
    CHECK(clean_paste("rm \u202a\u202egpj\u202c") == "rm \u202a\u202egpj\u202c");
    CHECK(clean_paste("\u2068\xc2\x9b\u2069\xe2\x81") == "\u2068\ufffd\u2069\ufffd\ufffd");
    CHECK_FALSE(shows_whole(line));
    CHECK(shows_whole("שלום\u200f 日本 “…” ─"));
    Pastes pastes;
    const auto mark = pastes.keep(line);
    CHECK(mark == "[pasted #1: 29 characters]");
    CHECK(pastes.expand("fix " + mark) == "fix " + line);
}

TEST_CASE("ui pastes: a few lines show whole, a long one or a long line as its mark", "[ui]") {
    CHECK(shows_whole("a\nb\nc\nd\ne\nf\ng"));
    CHECK(shows_whole("1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n"));
    CHECK_FALSE(shows_whole("1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11"));
    CHECK_FALSE(shows_whole(std::string(50'000, 'x')));
    CHECK_FALSE(shows_whole("a\tb"));
    Pastes pastes;
    CHECK(pastes.keep(std::string(1200, 'x')) == "[pasted #1: 1200 characters]");
    CHECK(pastes.keep("ä\tö") == "[pasted #2: 3 characters]");
}
