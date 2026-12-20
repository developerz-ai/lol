#include "lol/app/input.hpp"

#include <catch2/catch_test_macros.hpp>

using lol::app::as_utf8;
using lol::app::with_stdin;

TEST_CASE("app: piped stdin follows the prompt in a <stdin> block", "[app]") {
    CHECK(with_stdin("review this", "") == "review this");
    CHECK(with_stdin("review this", "+a\n") == "review this\n\n<stdin>\n+a\n</stdin>");
    CHECK(with_stdin("review this", "+a") == "review this\n\n<stdin>\n+a\n</stdin>");
    CHECK(with_stdin("", "only input\n") == "<stdin>\nonly input\n</stdin>");
}

TEST_CASE("app: text from outside that is not UTF-8 is made so, and says it was", "[app]") {
    const auto latin1 = as_utf8("caf\xe9 au lait");
    CHECK(latin1.replaced);
    CHECK(latin1.text == "caf\xEF\xBF\xBD au lait");
    const auto fine = as_utf8("caf\xc3\xa9 \xe2\x82\xac");
    CHECK_FALSE(fine.replaced);
    CHECK(fine.text == "caf\xc3\xa9 \xe2\x82\xac");
    CHECK_FALSE(as_utf8("").replaced);
}
