#include "lol/update/gunzip.hpp"

#include "support/update_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::update;

TEST_CASE("gunzip rejects corrupt input", "[update]") {
    const std::string data = "hello, lol\n";
    const auto good = test::gzip(data, crc32(data));

    SECTION("not gzip") {
        CHECK(gunzip("hello world, not gzip", 1024).error().code == Code::corrupt);
    }
    SECTION("truncated") {
        CHECK(!gunzip(good.substr(0, good.size() - 9), 1024).has_value());
    }
    SECTION("bad crc") {
        const auto bad = test::gzip(data, crc32(data) ^ 1U);
        CHECK(gunzip(bad, 1024).error().code == Code::corrupt);
    }
    SECTION("flipped deflate byte") {
        auto bad = good;
        bad[12] = static_cast<char>(bad[12] ^ 0x55);
        CHECK(!gunzip(bad, 1024).has_value());
    }
    SECTION("over the size limit") {
        CHECK(gunzip(good, data.size() - 1).error().code == Code::corrupt);
    }
}

TEST_CASE("gunzip round-trips data", "[update]") {
    std::string big;
    for (int i = 0; i < 100'000; ++i) {
        big += static_cast<char>((i * 7919) % 251);
    }
    for (const auto& data : {std::string{}, std::string{"lol"}, big}) {
        const auto out = gunzip(test::gzip(data, crc32(data)), data.size() + 1);
        REQUIRE(out.has_value());
        CHECK(*out == data);
    }
}

TEST_CASE("crc32 matches the standard check value", "[update]") {
    CHECK(crc32("123456789") == 0xcbf43926U);
}
