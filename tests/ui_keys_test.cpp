#include "lol/ui/keys.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::ui;
using test::key;
using test::text_key;
using V = std::vector<Key>;

TEST_CASE("ui keys: the terminal's answer to where the cursor is, is no key", "[ui]") {
    CHECK(decode_keys("a\x1b[17;3R") == V{text_key(U'a'), key(KeyKind::other)});
    CHECK(decode_keys("\x1b[R") == V{key(KeyKind::other)});
}

TEST_CASE("ui keys: truncated and unknown sequences decode as other", "[ui]") {
    CHECK(decode_keys("\x1b[1") == V{key(KeyKind::other)});
    CHECK(decode_keys("\x1b[1;5A") == V{key(KeyKind::other)}); // Ctrl-Up: not used
    CHECK(decode_keys("\x1bx") == V{key(KeyKind::other)});     // Alt-x
    CHECK(decode_keys("\x01") == V{key(KeyKind::other)});
    CHECK(decode_keys("\x16\x11") == V{key(KeyKind::other), key(KeyKind::other)}); // Ctrl-V, Ctrl-Q
    CHECK(decode_keys("\xe2\x94") == V{key(KeyKind::other)});
    CHECK(decode_keys("").empty());
}

TEST_CASE("ui keys: text, editing keys, arrows, Esc", "[ui]") {
    CHECK(decode_keys("ab") == V{text_key('a'), text_key('b')});
    CHECK(decode_keys("é→") == V{text_key(U'é'), text_key(U'→')});
    CHECK(decode_keys("\r\n\x7f\x08\t\x03\x04") == V{key(KeyKind::enter),
                                                     key(KeyKind::enter),
                                                     key(KeyKind::backspace),
                                                     key(KeyKind::backspace),
                                                     key(KeyKind::tab),
                                                     key(KeyKind::ctrl_c),
                                                     key(KeyKind::ctrl_d)});
    CHECK(decode_keys("\x1b[A\x1b[B\x1b[C\x1b[D\x1bOA") == V{key(KeyKind::up),
                                                             key(KeyKind::down),
                                                             key(KeyKind::right),
                                                             key(KeyKind::left),
                                                             key(KeyKind::up)});
    CHECK(decode_keys("\x1b") == V{key(KeyKind::esc)});
    CHECK(decode_keys("\x1b\x1b[A") == V{key(KeyKind::esc), key(KeyKind::up)});
}

TEST_CASE("ui keys: a paste is text, whatever is in it", "[ui]") {
    const auto pasted = [](std::u32string_view text) {
        V keys;
        for (const auto ch : text) {
            keys.push_back({KeyKind::pasted, ch});
        }
        return keys;
    };
    CHECK(decode_keys("\x1b[200~1\r\x03\x1b[A\ré\r\x1b[201~") == pasted(U"1  é"));
    CHECK(decode_keys("\x1b[200~ab") == pasted(U"ab")); // its end never came
    CHECK(decode_keys("\x1b[200~\x1b[201~").empty());
    auto then_enter = pasted(U"x");
    then_enter.push_back(key(KeyKind::enter));
    CHECK(decode_keys("\x1b[200~x\x1b[201~\r") == then_enter);
    // A log pasted by mistake does not become a filter of megabytes.
    CHECK(decode_keys("\x1b[200~" + std::string(100'000, 'x') + "\x1b[201~").size() == 200);
}

TEST_CASE("ui keys: incomplete_tail finds a key cut short", "[ui]") {
    CHECK(incomplete_tail("") == 0);
    CHECK(incomplete_tail("abc") == 0);
    CHECK(incomplete_tail("a\x1b") == 1);
    CHECK(incomplete_tail("a\x1b[") == 2);
    CHECK(incomplete_tail("a\x1b[1;5") == 5);
    CHECK(incomplete_tail("a\x1b[A") == 0);
    CHECK(incomplete_tail("\x1bOA") == 0);
    CHECK(incomplete_tail("\x1bx") == 0);    // Alt+x
    CHECK(incomplete_tail("\xe2\x94") == 2); // two of the three bytes of `─`
    CHECK(incomplete_tail("\xe2\x94\x80") == 0);
    CHECK(incomplete_tail("\xc3") == 1);
}
