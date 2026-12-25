#include "lol/ui/pastes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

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

TEST_CASE("ui pastes: a line comes apart into what was typed and what was pasted", "[ui]") {
    using Pieces = std::vector<Pastes::Piece>;
    Pastes pastes;
    const auto log = pastes.keep("one\ntwo\n");
    const auto spec = pastes.keep("about " + log);
    CHECK(pastes.pieces("").empty());
    CHECK(pastes.pieces("fix it") == Pieces{{.text = "fix it"}});
    // By hand, or cut: typed text, whatever it looks like.
    CHECK(pastes.pieces("[pasted #1: 2 lines]") == Pieces{{.text = "[pasted #1: 2 lines]"}});
    const auto cut = log.substr(0, log.size() - 1);
    CHECK(pastes.pieces(cut + " x") == Pieces{{.text = cut + " x"}});
    // Side by side, and one that holds the mark of another.
    CHECK(pastes.pieces(log + spec) ==
          Pieces{{.text = "one\ntwo\n", .pasted = true}, {.text = "about " + log, .pasted = true}});
    CHECK(pastes.pieces("see " + log + " and") ==
          Pieces{{.text = "see "}, {.text = "one\ntwo\n", .pasted = true}, {.text = " and"}});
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

TEST_CASE("ui pastes: for a model a paste stands apart from the words around it", "[ui]") {
    Pastes pastes;
    const auto rows = pastes.keep(" ● worker:a  edit x.cpp\n ● worker:b  bash make\n");
    const auto log = pastes.keep("error: no");
    // Only a paste: the text itself, however it is sent.
    CHECK(pastes.expand_marked(rows) == pastes.expand(rows));
    CHECK(pastes.expand_marked(" " + log + "\n") == "error: no");
    CHECK(pastes.expand_marked("no paste") == "no paste");
    CHECK(pastes.expand_marked("").empty());
    CHECK(pastes.expand_marked("also in ui " + rows + " the name") ==
          "also in ui\n<pasted #1>\n ● worker:a  edit x.cpp\n ● worker:b  bash make\n</pasted #1>\n"
          "the name");
    CHECK(pastes.expand_marked(log + ": why?") == "<pasted #2>\nerror: no\n</pasted #2>\n: why?");
    // Several, on lines of their own or not, are told apart, with or without words.
    CHECK(pastes.expand_marked("a\n" + log + "\n  b") ==
          "a\n<pasted #2>\nerror: no\n</pasted #2>\n  b");
    CHECK(pastes.expand_marked(log + log) ==
          "<pasted #2>\nerror: no\n</pasted #2>\n<pasted #2>\nerror: no\n</pasted #2>");
    // What only looks like a mark is the words it shows, also inside a paste.
    const auto quoted = pastes.keep("about " + log);
    CHECK(pastes.expand_marked("see " + quoted) ==
          "see\n<pasted #3>\nabout " + log + "\n</pasted #3>");
    CHECK(pastes.expand_marked("see [pasted #1: 2 lines]") == "see [pasted #1: 2 lines]");
}

TEST_CASE("ui pastes: a few lines show whole, more or a long line as its mark", "[ui]") {
    CHECK(shows_whole("a\nb\nc"));
    CHECK(shows_whole("1\n2\n3\n"));
    CHECK_FALSE(shows_whole("1\n2\n3\n4"));
    CHECK(shows_whole(std::string(400, 'x')));
    CHECK_FALSE(shows_whole(std::string(401, 'x')));
    CHECK_FALSE(shows_whole("a\tb"));
    Pastes pastes;
    CHECK(pastes.keep(std::string(1200, 'x')) == "[pasted #1: 1200 characters]");
    CHECK(pastes.keep("ä\tö") == "[pasted #2: 3 characters]");
}
