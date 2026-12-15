#include "lol/ui/keys.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::ui;
using test::key;
using test::text_key;
using V = std::vector<Key>;

TEST_CASE("ui keys: truncated and unknown sequences decode as other", "[ui]") {
    CHECK(decode_keys("\x1b[1") == V{key(KeyKind::other)});
    CHECK(decode_keys("\x1b[1;5A") == V{key(KeyKind::other)}); // Ctrl-Up: not used
    CHECK(decode_keys("\x1bx") == V{key(KeyKind::other)});     // Alt-x
    CHECK(decode_keys("\x01") == V{key(KeyKind::other)});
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
