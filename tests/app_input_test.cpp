#include "lol/app/input.hpp"

#include <catch2/catch_test_macros.hpp>

using lol::app::with_stdin;

TEST_CASE("app: piped stdin follows the prompt in a <stdin> block", "[app]") {
    CHECK(with_stdin("review this", "") == "review this");
    CHECK(with_stdin("review this", "+a\n") == "review this\n\n<stdin>\n+a\n</stdin>");
    CHECK(with_stdin("review this", "+a") == "review this\n\n<stdin>\n+a\n</stdin>");
    CHECK(with_stdin("", "only input\n") == "<stdin>\nonly input\n</stdin>");
}
