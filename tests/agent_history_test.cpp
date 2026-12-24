#include "lol/agent/history.hpp"

#include <catch2/catch_test_macros.hpp>

using lol::agent::opening;

TEST_CASE("agent history: the opening of a text says that there is more", "[agent]") {
    CHECK(opening("").empty());
    CHECK(opening(" \n \n").empty());
    CHECK(opening("make test") == "make test");
    CHECK(opening("\n  make test\n") == "make test"); // blank lines around it are no more of it
    CHECK(opening("set -e\nmake test") == "set -e …");
    CHECK(opening("abcdef", 4) == "abcd…");
    CHECK(opening("abcä", 4) == "abc…"); // never half a character
    CHECK(opening("abcd\nef", 4) == "abcd …");
}
