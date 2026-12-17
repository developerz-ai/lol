// Public documents (models.dev): asked with their ETag, kept however old, one refresh at a time.

#include "lol/provider/public_doc.hpp"

#include "support/provider_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

std::expected<std::string, std::string> first_word(std::string_view body) {
    if (body.empty()) {
        return std::unexpected("empty document");
    }
    return std::string{body.substr(0, body.find(' '))};
}

constexpr PublicDoc kDoc{.key = "doc:v1",
                         .url = "https://facts.example.test/data.csv",
                         .name = "facts",
                         .digest = first_word};

struct World {
    FakeTransport net;
    MemoryKv kv;
    FakeClock clock;

    std::expected<DocCopy, Error> fetch() { return run(fetch_doc(net, kv, clock, kDoc)); }
};

} // namespace

TEST_CASE("public doc: a failed fetch, a bad status or a changed format keeps the old copy",
          "[provider][catalog]") {
    World w;
    CHECK_FALSE(cached_doc(w.kv, kDoc).has_value());
    w.net.push(response(200, "alpha beta"));
    REQUIRE(w.fetch().has_value());
    w.clock.advance(std::chrono::hours{24 * 400});

    w.net.push(net_error(lol::net::Code::resolve, "no dns"));
    w.net.push(response(503, "busy"));
    w.net.push(response(200, ""));
    for (int i = 0; i < 3; ++i) {
        CHECK_FALSE(w.fetch().has_value());
        CHECK(must(cached_doc(w.kv, kDoc)).digest == "alpha");
    }
}

TEST_CASE("public doc: an unchanged document costs a 304 and counts as new again",
          "[provider][catalog]") {
    World w;
    w.net.push(response(200, "alpha beta", {{"ETag", "W/\"1\""}}));
    REQUIRE(w.fetch().has_value());
    CHECK_FALSE(lol::net::find_header(w.net.requests[0].headers, "if-none-match").has_value());

    w.clock.advance(std::chrono::hours{7});
    w.net.push(response(304, ""));
    const auto same = w.fetch();
    REQUIRE(same.has_value());
    CHECK(same->digest == "alpha");
    CHECK(same->fetched == w.clock.now());
    CHECK(must(cached_doc(w.kv, kDoc)).fetched == w.clock.now());
    CHECK(lol::net::find_header(w.net.requests[1].headers, "if-none-match") == "W/\"1\"");

    w.net.push(response(200, "gamma", {{"ETag", "W/\"2\""}}));
    CHECK(w.fetch()->digest == "gamma");
    // Nothing about the user goes out: no key, only what any client sends.
    for (const auto& r : w.net.requests) {
        CHECK_FALSE(lol::net::find_header(r.headers, "authorization").has_value());
        CHECK_FALSE(lol::net::find_header(r.headers, "x-api-key").has_value());
        CHECK_FALSE(r.url.contains('?'));
    }
}

TEST_CASE("public doc: a lost digest is fetched whole, never answered with a 304",
          "[provider][catalog]") {
    World w;
    w.net.push(response(200, "alpha", {{"ETag", "W/\"1\""}}));
    REQUIRE(w.fetch().has_value());
    w.kv.values.erase("doc:v1");
    CHECK_FALSE(cached_doc(w.kv, kDoc).has_value());
    w.net.push(response(200, "alpha"));
    REQUIRE(w.fetch().has_value());
    CHECK_FALSE(lol::net::find_header(w.net.requests[1].headers, "if-none-match").has_value());
}

TEST_CASE("claim_refresh: one process at a time, and again after two minutes",
          "[provider][catalog]") {
    MemoryKv kv;
    FakeClock clock;
    CHECK(claim_refresh(kv, clock.now(), "list"));
    CHECK_FALSE(claim_refresh(kv, clock.now(), "list"));
    CHECK(claim_refresh(kv, clock.now(), "another list"));
    clock.advance(std::chrono::minutes{2});
    CHECK(claim_refresh(kv, clock.now(), "list"));
    // A clock set back must not hold the claim for as long as it was ahead.
    CHECK(claim_refresh(kv, clock.now() - std::chrono::hours{5}, "list"));
}
