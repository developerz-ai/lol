#include "lol/simd/utf8.hpp"

#include "support/simd_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace {

using lol::simd::utf8_floor;
using lol::simd::valid_utf8;
using lol::test::ScopedImplementation;

constexpr std::string_view kFffd = "\xEF\xBF\xBD";

std::string fffd(std::string_view before, std::string_view after) {
    return std::string{before} + std::string{kFffd} + std::string{after};
}

} // namespace

TEST_CASE("utf8: a byte that starts no character becomes U+FFFD", "[simd]") {
    CHECK(valid_utf8("caf\xe9") == fffd("caf", ""));
    CHECK(valid_utf8("\xff\xfe.txt") == fffd("", fffd("", ".txt")));
    // A lead without its continuation, an overlong form, a surrogate, past U+10FFFF.
    CHECK(valid_utf8("a\xe2\x82") == fffd("a", fffd("", "")));
    CHECK(valid_utf8("\xc0\xaf") == fffd("", fffd("", "")));
    CHECK(valid_utf8("\xed\xa0\x80x") == fffd("", fffd("", fffd("", "x"))));
    CHECK(valid_utf8("\xf4\x90\x80\x80") == fffd("", fffd("", fffd("", fffd("", "")))));
    // Bad bytes after a long ASCII run (the SIMD skip) and between good characters.
    const std::string run(300, 'x');
    CHECK(valid_utf8(run + "\x80" + "\xe2\x82\xac") == fffd(run, "\xe2\x82\xac"));
}

TEST_CASE("utf8: valid text comes back unchanged on every implementation", "[simd]") {
    const std::string text = "plain\tascii\n\x01 caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80 " +
                             std::string(200, 'y') + "\xe4\xb8\xad";
    for (const auto& name : lol::simd::implementations()) {
        ScopedImplementation use{name};
        CHECK(valid_utf8(text) == text);
        CHECK(valid_utf8("") == "");
        CHECK(valid_utf8(std::string(1000, 'a') + "\xe9") == fffd(std::string(1000, 'a'), ""));
    }
}

TEST_CASE("utf8: a cut never splits a character", "[simd]") {
    const std::string euro = "ab\xe2\x82\xac"; // the euro sign at bytes 2..4
    CHECK(utf8_floor(euro, 2) == 2);
    CHECK(utf8_floor(euro, 3) == 2);
    CHECK(utf8_floor(euro, 4) == 2);
    CHECK(utf8_floor(euro, 5) == 5);
    CHECK(utf8_floor(euro, 99) == 5);
    CHECK(utf8_floor("", 4) == 0);
    CHECK(utf8_floor("\xf0\x9f\x98\x80", 3) == 0);
    // A stray continuation or a bad lead is one byte of its own: the cut stays where asked.
    CHECK(utf8_floor("a\x80\x80\x80", 3) == 3);
    CHECK(utf8_floor("caf\xe9z", 4) == 4);
    // A euro sign across byte 4096 is cut before it.
    const std::string big = std::string(4095, 'x') + "\xe2\x82\xac";
    CHECK(utf8_floor(big, 4096) == 4095);
    CHECK(valid_utf8(big.substr(0, utf8_floor(big, 4096))) == big.substr(0, 4095));
}
