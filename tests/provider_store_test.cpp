#include "lol/provider/store_bridge.hpp"
#include "lol/store/catalog.hpp"
#include "lol/store/db.hpp"

#include "support/provider_fakes.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <chrono>
#include <string>
#include <vector>

using namespace lol::provider;
using namespace lol::provider::testing;
using lol::test::TempDir;

namespace {

constexpr std::string_view kList = R"json({"object":"list","data":[
  {"id":"gpt-test","object":"model","created":1790000000,"owned_by":"openai"}]})json";

constexpr std::string_view kPricedList = R"json({"data":[
  {"id":"anthropic/claude-test","name":"Claude Test","context_length":200000,
   "pricing":{"prompt":"0.000003","completion":"0.000015"}}]})json";

Endpoint ep(std::string name, std::string base, std::string profile = "work") {
    return Endpoint{.name = std::move(name),
                    .profile = std::move(profile),
                    .base_url = std::move(base),
                    .key = "k",
                    .dialect = Dialect::openai_chat};
}

lol::store::Db open_db(const TempDir& dir) {
    auto db = lol::store::Db::open(dir.path() / "lol.db");
    REQUIRE(db.has_value());
    return std::move(*db);
}

} // namespace

TEST_CASE("refresh_catalog: a provider from another profile is refused, nothing fetched",
          "[provider][store]") {
    const TempDir dir;
    auto db = open_db(dir);
    FakeTransport t;
    StoreKv kv(db);
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    const std::vector<Endpoint> endpoints{ep("openai", "https://api.openai.com/v1", "home")};

    const auto r = run(refresh_catalog(catalog, db, "work", endpoints, clock.now()));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::config);
    CHECK(t.requests.empty());
}

TEST_CASE("refresh_catalog: a failed listing keeps the stored list as it was",
          "[provider][store]") {
    const TempDir dir;
    auto db = open_db(dir);
    FakeTransport t;
    StoreKv kv(db);
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    const std::vector<Endpoint> endpoints{ep("openai", "https://api.openai.com/v1"),
                                          ep("openrouter", "https://openrouter.ai/api/v1")};
    const auto day_ago = clock.now() - std::chrono::hours{25};
    const std::vector<lol::store::catalog::Model> old{
        {.provider = "openai", .id = "old-model", .context = 1, .price_in = {}, .price_out = {}}};
    REQUIRE(lol::store::catalog::put(db, "work", old, day_ago).has_value());
    t.push(response(200, std::string{kList}));
    t.push(net_error(lol::net::Code::resolve, "no dns")); // models.dev: not fatal
    t.push(response(401, "bad key"));                     // the second provider's list

    const auto r = run(refresh_catalog(catalog, db, "work", endpoints, clock.now()));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 401);
    const auto fetched = lol::store::catalog::fetched_at(db, "work");
    REQUIRE(fetched.has_value());
    CHECK(*fetched == day_ago);
    const auto kept = lol::store::catalog::list(db, "work");
    REQUIRE(kept.has_value());
    REQUIRE(kept->size() == 1);
    CHECK(kept->at(0).id == "old-model");
}

TEST_CASE("refresh_catalog: stale lists are refetched into lol.db, fresh ones are not",
          "[provider][store]") {
    const TempDir dir;
    auto db = open_db(dir);
    FakeTransport t;
    StoreKv kv(db);
    FakeClock clock;
    Catalog catalog(t, kv, clock);
    const std::vector<Endpoint> endpoints{ep("openai", "https://api.openai.com/v1"),
                                          ep("openrouter", "https://openrouter.ai/api/v1")};
    t.push(response(200, std::string{kList}));
    t.push(net_error(lol::net::Code::resolve, "no dns"));
    t.push(response(200, std::string{kPricedList}));
    t.push(net_error(lol::net::Code::resolve, "no dns"));

    const auto first = run(refresh_catalog(catalog, db, "work", endpoints, clock.now()));
    REQUIRE(first.has_value());
    CHECK(*first);
    const auto stored = lol::store::catalog::list(db, "work");
    REQUIRE(stored.has_value());
    REQUIRE(stored->size() == 2);
    const auto& priced = stored->at(0).provider == "openrouter" ? stored->at(0) : stored->at(1);
    CHECK(priced.id == "anthropic/claude-test");
    CHECK(priced.context == 200000);
    CHECK_THAT(must(priced.price_in), Catch::Matchers::WithinAbs(3.0, 1e-9));
    CHECK_THAT(must(priced.price_out), Catch::Matchers::WithinAbs(15.0, 1e-9));
    CHECK(kv.last_error() == std::nullopt);

    const auto requests = t.requests.size();
    clock.advance(std::chrono::hours{1});
    const auto fresh = run(refresh_catalog(catalog, db, "work", endpoints, clock.now()));
    REQUIRE(fresh.has_value());
    CHECK_FALSE(*fresh);
    CHECK(t.requests.size() == requests);

    clock.advance(std::chrono::hours{24});
    t.push(response(200, std::string{kList}));
    t.push(net_error(lol::net::Code::resolve, "no dns"));
    t.push(response(200, std::string{kList}));
    t.push(net_error(lol::net::Code::resolve, "no dns"));
    const auto again = run(refresh_catalog(catalog, db, "work", endpoints, clock.now()));
    REQUIRE(again.has_value());
    CHECK(*again);
    CHECK(t.requests.size() > requests);
}

TEST_CASE("StoreKv: what is put is read back; a missing key is a miss, not an error",
          "[provider][store]") {
    const TempDir dir;
    auto db = open_db(dir);
    StoreKv kv(db);
    CHECK(kv.get("quirks:example.test") == std::nullopt);
    kv.put("quirks:example.test", R"({"developer_role":true})");
    CHECK(kv.get("quirks:example.test") == R"({"developer_role":true})");
    CHECK(kv.last_error() == std::nullopt);
}
