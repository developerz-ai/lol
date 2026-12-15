#include "lol/provider/fuel.hpp"

#include "support/provider_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <string>
#include <thread>
#include <vector>

using namespace lol::provider;
using namespace lol::provider::testing;
using std::chrono::milliseconds;

namespace {

SystemTime at(std::string_view rfc3339) {
    return parse_rfc3339(rfc3339).value();
}

} // namespace

TEST_CASE("time parsers refuse junk", "[provider][fuel]") {
    for (const auto* bad : {"",
                            "2026-13-01T00:00:00Z",
                            "2026-02-30T00:00:00Z",
                            "2026-12-14 25:00:00",
                            "2026-12-14T12:00:00+0200",
                            "2026-12-14T12:00:00Q",
                            "soon"}) {
        CAPTURE(bad);
        CHECK_FALSE(parse_rfc3339(bad).has_value());
    }
    CHECK_FALSE(parse_http_date("Wed, 21 Oct 2015 07:28:00 UTC").has_value());
    CHECK_FALSE(parse_http_date("Wed, 21 Foo 2015 07:28:00 GMT").has_value());
    CHECK_FALSE(parse_duration("").has_value());
    CHECK_FALSE(parse_duration("5").has_value());
    CHECK_FALSE(parse_duration("1d").has_value());
}

TEST_CASE("time parsers", "[provider][fuel]") {
    const auto noon = at("2026-12-14T12:00:00Z");
    CHECK(at("2026-12-14T14:00:00+02:00") == noon);
    CHECK(at("2026-12-14T07:00:00-05:00") == noon);
    CHECK(at("2026-12-14T12:00:00.250Z") - noon == milliseconds{250});
    CHECK(at("2026-12-14T12:00:00.5Z") - noon == milliseconds{500});
    CHECK(at("2026-12-14T12:00:00") == noon);
    CHECK(parse_http_date("Mon, 14 Dec 2026 12:00:00 GMT") == noon);
    CHECK(parse_duration("1s") == milliseconds{1000});
    CHECK(parse_duration("6m0s") == milliseconds{360'000});
    CHECK(parse_duration("20ms") == milliseconds{20});
    CHECK(parse_duration("1h2m3.5s") == milliseconds{3'723'500});
}

TEST_CASE("retry_after", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    CHECK_FALSE(retry_after({}, now).has_value());
    CHECK_FALSE(
        retry_after(std::vector<lol::net::Header>{{"retry-after", "later"}}, now).has_value());
    CHECK(retry_after(std::vector<lol::net::Header>{{"Retry-After", "3"}}, now) ==
          milliseconds{3000});
    CHECK(
        retry_after(std::vector<lol::net::Header>{{"retry-after-ms", "150"}, {"retry-after", "3"}},
                    now) == milliseconds{150});
    CHECK(
        retry_after(std::vector<lol::net::Header>{{"retry-after", "Mon, 14 Dec 2026 12:01:00 GMT"}},
                    now) == milliseconds{60'000});
    CHECK(
        retry_after(std::vector<lol::net::Header>{{"retry-after", "Mon, 14 Dec 2026 11:00:00 GMT"}},
                    now) == milliseconds{0});
}

TEST_CASE("rate-limit headers: the scarcest window wins", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    CHECK_FALSE(reading_from_rate_limit_headers({}, now).has_value());
    CHECK_FALSE(reading_from_rate_limit_headers(
                    std::vector<lol::net::Header>{{"x-ratelimit-limit-requests", "0"},
                                                  {"x-ratelimit-remaining-requests", "0"}},
                    now)
                    .has_value());

    const std::vector<lol::net::Header> anthropic{
        {"anthropic-ratelimit-requests-limit", "50"},
        {"anthropic-ratelimit-requests-remaining", "49"},
        {"anthropic-ratelimit-tokens-limit", "100000"},
        {"anthropic-ratelimit-tokens-remaining", "82000"},
        {"anthropic-ratelimit-tokens-reset", "2026-12-14T12:00:30Z"}};
    const auto a = reading_from_rate_limit_headers(anthropic, now);
    REQUIRE(a.has_value());
    CHECK(a.value().label == "82% left");
    CHECK(a.value().reset_at == at("2026-12-14T12:00:30Z"));
    CHECK_FALSE(a.value().exhausted);

    const auto openai = fixture("openai/429.http");
    const auto o = reading_from_rate_limit_headers(openai.headers, now);
    REQUIRE(o.has_value());
    CHECK(o.value().exhausted);
    CHECK(o.value().label == "0% left");
    CHECK(o.value().reset_at == now + milliseconds{1000}); // the first exhausted window
}

TEST_CASE("OpenRouter key readings", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z"); // a Monday
    CHECK_FALSE(reading_from_openrouter_key("nope", now).has_value());
    CHECK_FALSE(
        reading_from_openrouter_key(R"({"data":{"limit":null,"usage":3}})", now).has_value());

    const auto r = reading_from_openrouter_key(
        R"({"data":{"label":"k","limit":100,"limit_remaining":41.7,"limit_reset":"monthly","usage":58.3}})",
        now);
    REQUIRE(r.has_value());
    CHECK(r.value().label == "OR $41 left");
    CHECK_THAT(r.value().left_fraction.value(), Catch::Matchers::WithinAbs(0.417, 1e-9));
    CHECK(r.value().reset_at == at("2027-01-01T00:00:00Z"));
    CHECK_FALSE(r.value().exhausted);

    const auto daily = reading_from_openrouter_key(
        R"({"data":{"limit":5,"limit_remaining":0,"limit_reset":"daily"}})", now);
    REQUIRE(daily.has_value());
    CHECK(daily.value().exhausted);
    CHECK(daily.value().reset_at == at("2026-12-15T00:00:00Z"));

    const auto weekly = reading_from_openrouter_key(
        R"({"data":{"limit":5,"limit_remaining":1,"limit_reset":"weekly"}})", now);
    CHECK(weekly.value().reset_at == at("2026-12-21T00:00:00Z"));
}

TEST_CASE("router pool status", "[provider][fuel]") {
    CHECK_FALSE(reading_from_pool_status("{}").has_value());
    CHECK_FALSE(reading_from_pool_status(R"({"accounts":[]})").has_value());
    const auto r = reading_from_pool_status(R"({"pool":"main","accounts":[
        {"id":"a","state":"ready"},{"id":"b","state":"ready"},{"id":"c","state":"ready"},
        {"id":"d","state":"ready"},
        {"id":"e","state":"cooling_down","resetAt":"2026-12-14T14:05:00Z"}]})");
    REQUIRE(r.has_value());
    CHECK(r.value().label == "pool 4/5 ready");
    CHECK(r.value().reset_at == at("2026-12-14T14:05:00Z"));
    CHECK_FALSE(r.value().exhausted);

    const auto empty = reading_from_pool_status(R"({"accounts":[
        {"state":"exhausted","resetAt":"2026-12-14T16:00:00Z"},
        {"state":"cooling_down","resetAt":"2026-12-14T14:05:00Z"}]})");
    CHECK(empty.value().exhausted);
    CHECK(empty.value().reset_at == at("2026-12-14T14:05:00Z"));
}

TEST_CASE("usage limits: only far resets are waits", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    CHECK_FALSE(usage_limit_reset(
        Error{.status = 503, .body = R"({"resetAt":"2026-12-14T13:00:00Z"})"}, now));
    CHECK_FALSE(usage_limit_reset(Error{.status = 429, .headers = {{"retry-after", "5"}}}, now));
    CHECK_FALSE(usage_limit_reset(Error{.status = 429, .body = "usage limit reached"}, now));

    CHECK(usage_limit_reset(Error{.status = 429, .headers = {{"retry-after", "3600"}}}, now) ==
          at("2026-12-14T13:00:00Z"));
    CHECK(usage_limit_reset(
              Error{.status = 429,
                    .body = R"({"error":{"details":[{"reset_at":"2026-12-14T13:00:00Z"}]}})"},
              now) == at("2026-12-14T13:00:00Z"));
    CHECK(usage_limit_reset(Error{.status = 402, .body = R"({"resets_at":1797253200})"}, now) ==
          at("2026-12-14T13:00:00Z"));
    CHECK(usage_limit_reset(
              Error{.status = 429,
                    .body = "Claude usage limit reached · resets at 2026-12-14T13:00:00Z"},
              now) == at("2026-12-14T13:00:00Z"));
    CHECK(usage_limit_reset(
              Error{.status = 429,
                    .headers = {{"anthropic-ratelimit-tokens-limit", "10"},
                                {"anthropic-ratelimit-tokens-remaining", "0"},
                                {"anthropic-ratelimit-tokens-reset", "2026-12-14T12:30:00Z"}}},
              now) == at("2026-12-14T12:30:00Z"));
}

TEST_CASE("fuel gauge", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    FuelGauge g;
    CHECK_FALSE(g.reading("x").has_value());
    CHECK_FALSE(g.exhausted_until("x", now).has_value());
    g.update("x",
             FuelReading{.label = "pool 0/2 ready",
                         .reset_at = now + std::chrono::hours{1},
                         .exhausted = true});
    CHECK(g.exhausted_until("x", now) == now + std::chrono::hours{1});
    CHECK_FALSE(g.exhausted_until("x", now + std::chrono::hours{2}).has_value()); // reset passed
    g.mark_exhausted("y", now + std::chrono::minutes{5});
    CHECK(g.reading("y").value().label == "out of fuel");
    CHECK(g.exhausted_until("y", now) == now + std::chrono::minutes{5});
}

TEST_CASE("fuel fetches", "[provider][fuel]") {
    FakeTransport t;
    const auto now = at("2026-12-14T12:00:00Z");
    const Endpoint openrouter{
        .name = "openrouter", .base_url = "https://openrouter.ai/api/v1", .key = "k"};
    const Endpoint router{.name = "mar", .base_url = "https://router.example.test", .key = "k"};

    t.push(response(401, "no"));
    const auto refused = run(read_openrouter_key(t, openrouter, now));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().status == 401);

    t.push(response(200, R"({"data":{"limit":10,"limit_remaining":5}})"));
    const auto key = run(read_openrouter_key(t, openrouter, now));
    REQUIRE(key.has_value());
    CHECK(key->value().label == "OR $5 left");
    CHECK(t.requests.back().url == "https://openrouter.ai/api/v1/key");

    t.push(response(200, R"({"accounts":[{"state":"ready"}]})"));
    const auto pool = run(read_pool_status(t, router, "main"));
    REQUIRE(pool.has_value());
    CHECK(pool->value().label == "pool 1/1 ready");
    CHECK(t.requests.back().url == "https://router.example.test/v1/pools/main/status");
}

TEST_CASE("pool events update the gauge as they arrive", "[provider][fuel]") {
    FakeTransport t;
    FuelGauge gauge;
    const Endpoint router{.name = "mar", .base_url = "https://router.example.test", .key = "k"};

    t.push(net_error(lol::net::Code::connect, "down"));
    CHECK_FALSE(run(watch_pool_events(t, router, "main", gauge)).has_value());

    t.push(response(
        200,
        "event: pool\ndata: "
        "{\"accounts\":[{\"state\":\"cooling_down\",\"resetAt\":\"2026-12-14T14:05:00Z\"}]}\n\n"
        ": heartbeat\n\n"
        "event: pool\ndata: {\"accounts\":[{\"state\":\"ready\"},{\"state\":\"ready\"}]}"));
    REQUIRE(run(watch_pool_events(t, router, "main", gauge)).has_value());
    CHECK(gauge.reading("mar").value().label ==
          "pool 2/2 ready"); // the unterminated last event counts too
    CHECK(t.requests.back().url == "https://router.example.test/v1/pools/main/events");
}

TEST_CASE("fuel gauge is safe to share across threads", "[provider][fuel][concurrency]") {
    const auto now = at("2026-12-14T12:00:00Z");
    FuelGauge g;
    std::vector<std::jthread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&g, now, t] {
            const auto name = "p" + std::to_string(t % 2);
            for (int i = 0; i < 500; ++i) {
                g.update(name, FuelReading{.label = std::to_string(i)});
                g.mark_exhausted(name, now + std::chrono::seconds{i + 1});
                (void)g.exhausted_until(name, now);
                (void)g.reading(name);
            }
        });
    }
    threads.clear(); // joins
    CHECK(g.exhausted_until("p0", now).has_value());
    CHECK(g.exhausted_until("p1", now).has_value());
}
