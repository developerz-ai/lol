#include "lol/net/digest.hpp"

#include <openssl/evp.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <format>
#include <latch>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::string hex_digest(const EVP_MD* md, std::string_view bytes) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned size = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, md, nullptr) != 1) {
        return "failed";
    }
    std::string out;
    for (unsigned i = 0; i < size; ++i) {
        out += std::format("{:02x}", digest.at(i));
    }
    return out;
}

std::string hex(const lol::net::Sha256& digest) {
    std::string out;
    for (const unsigned char c : digest) {
        out += std::format("{:02x}", c);
    }
    return out;
}

constexpr std::string_view kSha1Abc = "a9993e364706816aba3e25717850c26c9cd0d89d";
constexpr std::string_view kSha256Abc =
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

} // namespace

TEST_CASE("digest: the FIPS 180-2 vectors", "[net]") {
    REQUIRE(lol::net::sha1() != nullptr);
    REQUIRE(lol::net::sha256() != nullptr);
    CHECK(hex_digest(lol::net::sha1(), "abc") == kSha1Abc);
    CHECK(hex_digest(lol::net::sha256(), "abc") == kSha256Abc);
    CHECK(lol::net::sha256() == lol::net::sha256()); // fetched once
}

TEST_CASE("digest: SHA-256 without the provider layer gives the same answers", "[net]") {
    CHECK(hex(lol::net::sha256_of("abc")) == kSha256Abc);
    CHECK(hex(lol::net::sha256_of("")) == hex_digest(lol::net::sha256(), ""));
    const std::string long_text(1000, 'x');
    CHECK(hex(lol::net::sha256_of(long_text)) == hex_digest(lol::net::sha256(), long_text));
}

TEST_CASE("digest: HMAC-SHA256, the RFC 4231 vectors", "[net]") {
    CHECK(hex(lol::net::hmac_sha256(std::string(20, '\x0b'), "Hi There")) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    CHECK(hex(lol::net::hmac_sha256("Jefe", "what do ya want for nothing?")) ==
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    // A key longer than the hash's block is hashed first.
    CHECK(hex(lol::net::hmac_sha256(std::string(131, '\xaa'),
                                    "Test Using Larger Than Block-Size Key - Hash Key First")) ==
          "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

// Its own process (one ctest entry per case): these are the process's first digests, made on
// several threads at once, as two providers' model lists are read at startup. Under TSan without
// a symbolizer, EVP_sha256() here was a race report inside OpenSSL's name table.
TEST_CASE("digest: first uses on several threads at once", "[net][concurrency]") {
    constexpr std::size_t kThreads = 8;
    std::latch go{kThreads};
    std::vector<std::string> got(kThreads * 2);
    {
        std::vector<std::jthread> threads;
        for (std::size_t i = 0; i < kThreads; ++i) {
            threads.emplace_back([&, i] {
                go.arrive_and_wait();
                got[i * 2] = hex_digest(lol::net::sha256(), "abc");
                got[(i * 2) + 1] = hex_digest(lol::net::sha1(), "abc");
            });
        }
    }
    for (std::size_t i = 0; i < kThreads; ++i) {
        CHECK(got[i * 2] == kSha256Abc);
        CHECK(got[(i * 2) + 1] == kSha1Abc);
    }
}
