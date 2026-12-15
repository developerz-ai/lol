#include "lol/store/catalog.hpp"
#include "lol/store/kv.hpp"

#include "support/store_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::store;
using lol::store::test::FakeClock;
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

TEST_CASE("catalog: an unknown profile is stale and empty", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    CHECK(catalog::stale(*db, "work", clock.at()).value());
    CHECK(catalog::list(*db, "work").value().empty());
    CHECK_FALSE(catalog::fetched_at(*db, "work").value());
}

TEST_CASE("catalog: put replaces the profile's list and keeps unknown prices unknown", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    REQUIRE(catalog::put(
        *db,
        "work",
        {{.provider = "or", .id = "a", .context = 200000, .price_in = 3.0, .price_out = 15.0},
         {.provider = "or", .id = "b", .context = 128000, .price_in = {}, .price_out = {}}},
        clock.at()));
    REQUIRE(
        catalog::put(*db,
                     "home",
                     {{.provider = "x", .id = "c", .context = 1, .price_in = {}, .price_out = {}}},
                     clock.at()));
    REQUIRE(catalog::put(
        *db,
        "work",
        {{.provider = "or", .id = "b", .context = 256000, .price_in = 1.0, .price_out = {}}},
        clock.at()));
    const auto work = catalog::list(*db, "work").value();
    REQUIRE(work.size() == 1);
    CHECK(work[0].id == "b");
    CHECK(work[0].context == 256000);
    CHECK(work[0].price_in == 1.0);
    CHECK_FALSE(work[0].price_out);
    CHECK(catalog::list(*db, "home").value().size() == 1);
}

TEST_CASE("catalog: a list goes stale after 24 h", "[store]") {
    const TempDir dir;
    FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    REQUIRE(
        catalog::put(*db,
                     "work",
                     {{.provider = "p", .id = "m", .context = 1, .price_in = {}, .price_out = {}}},
                     clock.at()));
    clock.advance(std::chrono::hours(23));
    CHECK_FALSE(catalog::stale(*db, "work", clock.at()).value());
    clock.advance(std::chrono::hours(2));
    CHECK(catalog::stale(*db, "work", clock.at()).value());
}
