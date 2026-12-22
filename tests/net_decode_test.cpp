// Content-Encoding decoded as the body streams in: every gzip member, each trailer checked.

#include "lol/net/decode.hpp"

#include "support/compress.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

using lol::net::BodyDecoder;
using lol::net::Code;
using lol::net::Coding;

namespace {

std::string text(std::size_t n, std::string_view seed) {
    std::string out;
    while (out.size() < n) {
        out += seed;
        out += std::to_string(out.size());
    }
    return out;
}

// `body` fed in `piece`-byte writes, then finished: what it decodes to, or why not.
std::expected<std::string, lol::net::Error>
decode(Coding coding, std::string_view body, std::size_t piece, std::size_t max = 1UZ << 20U) {
    BodyDecoder decoder(coding);
    std::string out;
    for (std::size_t at = 0; at < body.size(); at += piece) {
        if (auto r = decoder.write(body.substr(at, piece), out, max); !r) {
            return std::unexpected(r.error());
        }
    }
    if (auto r = decoder.finish(out, max); !r) {
        return std::unexpected(r.error());
    }
    return out;
}

} // namespace

TEST_CASE("decode: a gzip body of two members is both of them", "[net][decode]") {
    const auto a = text(9'000, "first ");
    const auto b = text(7'000, "second ");
    const std::size_t piece = GENERATE(1UZ, 7UZ, 4096UZ, 1UZ << 20U);
    auto got = decode(Coding::gzip, lol::test::gzip(a) + lol::test::gzip(b), piece);
    REQUIRE(got.has_value());
    CHECK(*got == a + b);
}

TEST_CASE("decode: the cap holds over every gzip member together", "[net][decode]") {
    const auto a = text(6'000, "a ");
    auto got = decode(Coding::gzip, lol::test::gzip(a) + lol::test::gzip(a), 512, 10'000);
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error().code == Code::too_large);
    CHECK(got.error().message == "response body over 10000 bytes");
}

TEST_CASE("decode: a second gzip member cut short is an error", "[net][decode]") {
    const auto a = text(3'000, "a ");
    const auto second = lol::test::gzip(a);
    auto got = decode(Coding::gzip, lol::test::gzip(a) + second.substr(0, second.size() / 2), 64);
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error().code == Code::protocol);
    CHECK(got.error().message == "gzip body cut short");
}

TEST_CASE("decode: bytes after the last gzip member that start none are dropped", "[net][decode]") {
    const auto a = text(3'000, "a ");
    auto got = decode(Coding::gzip, lol::test::gzip(a) + std::string(5, '\0'), 3);
    REQUIRE(got.has_value());
    CHECK(*got == a);
}

TEST_CASE("decode: a gzip trailer that does not match the data is an error", "[net][decode]") {
    const auto a = text(5'000, "a ");
    auto gz = lol::test::gzip(a);
    const bool crc = GENERATE(true, false);
    const std::size_t piece = GENERATE(1UZ, 100UZ, 1UZ << 20U);
    gz[gz.size() - (crc ? 8 : 4)] ^= 1; // the CRC-32's or the size's low byte
    auto got = decode(Coding::gzip, gz, piece);
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error().message == (crc ? "gzip body: CRC-32 mismatch" : "gzip body: size mismatch"));
}

TEST_CASE("decode: a zlib trailer that does not match the data is an error", "[net][decode]") {
    const auto a = text(5'000, "a ");
    auto z = lol::test::zlib_wrap(a);
    const std::size_t piece = GENERATE(1UZ, 100UZ, 1UZ << 20U);
    z.back() ^= 1;
    auto got = decode(Coding::deflate, z, piece);
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error().message == "deflate body: Adler-32 mismatch");
}

TEST_CASE("decode: matching trailers pass, whatever the pieces", "[net][decode]") {
    const auto a = text(20'000, "x ");
    const std::size_t piece = GENERATE(1UZ, 2UZ, 3UZ, 5UZ, 8UZ, 9UZ, 4096UZ, 1UZ << 20U);
    CHECK(decode(Coding::gzip, lol::test::gzip(a), piece) == a);
    CHECK(decode(Coding::deflate, lol::test::zlib_wrap(a), piece) == a);
    CHECK(decode(Coding::deflate, lol::test::deflate_raw(a), piece) == a);
}
