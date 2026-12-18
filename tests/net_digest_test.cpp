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
