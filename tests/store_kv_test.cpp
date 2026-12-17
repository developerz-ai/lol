#include "lol/store/kv.hpp"

#include "support/store_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::store;
using lol::store::test::TempDir;

TEST_CASE("kv: a missing key is nullopt, not an error", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    auto missing = kv::get(*db, "default_model");
    REQUIRE(missing);
    CHECK_FALSE(*missing);
}

TEST_CASE("kv: set overwrites, erase removes", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    REQUIRE(kv::set(*db, "default_model", "a"));
    REQUIRE(kv::set(*db, "default_model", "b"));
    CHECK(kv::get(*db, "default_model").value() == "b");
    REQUIRE(kv::erase(*db, "default_model"));
    CHECK_FALSE(kv::get(*db, "default_model").value());
}

TEST_CASE("kv: replace_if swaps only when the value is still the expected one", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    CHECK(kv::replace_if(*db, "stamp", std::nullopt, "1").value());
    CHECK_FALSE(kv::replace_if(*db, "stamp", std::nullopt, "2").value());
    CHECK_FALSE(kv::replace_if(*db, "stamp", "0", "2").value());
    CHECK(kv::replace_if(*db, "stamp", "1", "2").value());
    CHECK(kv::get(*db, "stamp").value() == "2");
}
