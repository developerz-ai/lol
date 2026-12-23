#include "lol/provider/fuel.hpp"
#include "lol/provider/provider.hpp"

#include "support/provider_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <format>
#include <string>
#include <thread>
#include <vector>

using namespace lol::provider;
using namespace lol::provider::testing;
using std::chrono::milliseconds;

namespace {

SystemTime at(std::string_view rfc3339) {
    return must(parse_rfc3339(rfc3339));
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

TEST_CASE("retry_after: values the clock cannot hold are no hint", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    for (const auto* v : {"inf", "nan", "-5", "1e300"}) {
        CAPTURE(v);
        CHECK_FALSE(retry_after(std::vector<lol::net::Header>{{"retry-after", v}}, now));
        CHECK_FALSE(retry_after(std::vector<lol::net::Header>{{"retry-after-ms", v}}, now));
    }
    // Past the longest park (eight days): a wrong number, never years of sleep.
    CHECK_FALSE(retry_after(std::vector<lol::net::Header>{{"retry-after", "100000000"}}, now));
    CHECK_FALSE(retry_after(
        std::vector<lol::net::Header>{{"retry-after", "Mon, 14 Dec 2099 12:00:00 GMT"}}, now));
    CHECK(retry_after(std::vector<lol::net::Header>{{"retry-after", "604800"}}, now) ==
          std::chrono::seconds{604800});
    CHECK_FALSE(parse_duration("99999999999999999999h").has_value());
    CHECK_FALSE(reading_from_openrouter_key(R"({"data":{"limit":1e308,"limit_remaining":1e308}})"));
    CHECK_FALSE(
        usage_limit_reset(Error{.status = 429, .body = R"({"resetAt":9223372036854775807})"}, now));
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
    CHECK(must(a).label == "82% left");
    CHECK(must(a).reset_at == at("2026-12-14T12:00:30Z"));
    CHECK_FALSE(must(a).exhausted);

    const auto openai = fixture("openai/429.http");
    const auto o = reading_from_rate_limit_headers(openai.headers, now);
    REQUIRE(o.has_value());
    CHECK(must(o).exhausted);
    CHECK(must(o).label == "0% left");
    CHECK(must(o).reset_at == now + milliseconds{1000}); // the first exhausted window
}

TEST_CASE("OpenRouter key readings", "[provider][fuel]") {
    CHECK_FALSE(reading_from_openrouter_key("nope").has_value());
    CHECK_FALSE(reading_from_openrouter_key(R"({"data":{"limit":null,"usage":3}})").has_value());

    const auto r = reading_from_openrouter_key(
        R"({"data":{"label":"k","limit":100,"limit_remaining":41.7,"limit_reset":"monthly","usage":58.3}})");
    REQUIRE(r.has_value());
    CHECK(must(r).label == "$41.70 of $100 left");
    CHECK_THAT(must(must(r).left_fraction), Catch::Matchers::WithinAbs(0.417, 1e-9));
    CHECK(must(r).account);

    // Spent: said, but no verdict. The 402 or 403 of a call is one, and a free model needs no
    // money.
    const auto spent = reading_from_openrouter_key(
        R"({"data":{"limit":5,"limit_remaining":0,"limit_reset":"daily"}})");
    CHECK(must(spent).label == "$0.00 of $5 left");
    CHECK_FALSE(must(spent).exhausted);

    // An admin's budget blocks before the key's own limit does.
    const auto budget = reading_from_openrouter_key(
        R"({"data":{"limit":500,"limit_remaining":406.5,"effective_budget":{"scope":"member",)"
        R"("limit_usd":50,"remaining_usd":10.25,"resets_at":"2026-12-21T00:00:00.000Z"}}})");
    CHECK(must(budget).label == "$10.25 of $50 left");
}

TEST_CASE("fuel gauge: a request window never hides what the account has left",
          "[provider][fuel]") {
    FuelGauge g;
    g.update("router", FuelReading{.label = "82% left"});
    g.update("router", FuelReading{.label = "pool 4/5 ready", .account = true});
    g.update("router", FuelReading{.label = "17% left"});
    CHECK(must(g.reading("router")).label == "pool 4/5 ready");
    g.update("router", FuelReading{.label = "pool 3/5 ready", .account = true});
    CHECK(must(g.reading("router")).label == "pool 3/5 ready");
}

TEST_CASE("usage limits: a free model's day and an admin's budget name when they start anew",
          "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    // openrouter.ai/docs/api_reference/errors-and-debugging: no Retry-After, a Unix time in ms.
    Error free{.kind = ErrorKind::http,
               .status = 429,
               .body =
                   R"({"error":{"message":"Rate limit exceeded: free-models-per-day","code":429}})",
               .headers = {{"x-ratelimit-limit", "50"},
                           {"x-ratelimit-remaining", "0"},
                           {"x-ratelimit-reset", "1797292800000"}}};
    CHECK(usage_limit_reset(free, now) == at("2026-12-15T00:00:00Z"));

    const Error budget{
        .kind = ErrorKind::http,
        .status = 403,
        .body = R"({"error":{"code":403,"message":"Org member budget limit exceeded","metadata":)"
                R"({"limit_source":"openrouter_guardrail_budget",)"
                R"("resets_at":"2026-12-21T00:00:00.000Z"}}})"};
    CHECK(usage_limit_reset(budget, now) == at("2026-12-21T00:00:00Z"));
    CHECK(out_of_credit(budget)); // without a day it is money, and nothing waits for that
}

TEST_CASE("a gateway's providers: accounts ready, logins needed, the earliest cooldown",
          "[provider][fuel]") {
    CHECK_FALSE(reading_from_router_providers("{}").has_value());
    CHECK_FALSE(reading_from_router_providers(R"({"object":"list","data":[]})").has_value());
    // multi-ai-router's GET /v1/providers (routes/v1/catalog.ts renderProviders).
    const auto r = reading_from_router_providers(R"({"object":"list","data":[
      {"id":"claude","accounts":3,"available":2,"active":2,"disabled":0,"cooling_down":0,
       "exhausted":0,"needs_reauth":1,"cooling":[]},
      {"id":"codex","accounts":2,"available":1,"active":1,"disabled":0,"cooling_down":1,
       "exhausted":0,"needs_reauth":0,
       "cooling":[{"cooldown_until":"2026-12-14T14:05:00.000Z","reason":"cooling-down",
                   "window":null,"reset_source":null},
                  {"cooldown_until":null,"reason":"cooling-down","window":null,
                   "reset_source":null}]}]})");
    REQUIRE(r.has_value());
    CHECK(must(r).label == "pool 3/5 ready, 1 needs login");
    CHECK(must(r).reset_at == at("2026-12-14T14:05:00Z"));
    CHECK_FALSE(must(r).exhausted);

    const auto empty = reading_from_router_providers(R"({"data":[
      {"id":"claude","accounts":2,"available":0,"needs_reauth":0,
       "cooling":[{"cooldown_until":"2026-12-14T16:00:00Z"},
                  {"cooldown_until":"2026-12-14T14:05:00Z"}]}]})");
    CHECK(must(empty).exhausted);
    CHECK(must(empty).label == "pool 0/2 ready");
    CHECK(must(empty).reset_at == at("2026-12-14T14:05:00Z"));
}

TEST_CASE("usage limits: a reset past eight days is no reset", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    CHECK_FALSE(
        usage_limit_reset(Error{.status = 429, .headers = {{"retry-after", "100000000"}}}, now));
    CHECK_FALSE(usage_limit_reset(
        Error{.status = 429, .body = R"({"resetAt":"2027-06-01T00:00:00Z"})"}, now));
    CHECK(usage_limit_reset(Error{.status = 429, .headers = {{"retry-after", "604800"}}}, now) ==
          at("2026-12-21T12:00:00Z"));
}

TEST_CASE("usage limits: an absolute reset is read against the server's Date", "[provider][fuel]") {
    // The server's clock is ten minutes behind ours: its 13:00 is our 13:10. Failure first: the
    // Date was dropped from every real error, so only a test that wrote its own had the skew.
    FakeTransport transport;
    transport.push(response(
        429,
        R"({"resetAt":"2026-12-14T13:00:00Z"})",
        {{"content-type", "application/json"}, {"Date", "Mon, 14 Dec 2026 11:50:00 GMT"}}));
    Provider provider(
        Endpoint{.name = "p", .base_url = "https://llm.example.test/v1", .key = "sk-test-012345"},
        {.transport = transport});
    RecordingSink sink;
    const Request request{.model = "m", .messages = {Message{.parts = {Text{"hi"}}}}};
    const auto reply = run(provider.stream(request, sink));
    REQUIRE_FALSE(reply.has_value());
    CHECK(usage_limit_reset(reply.error(), at("2026-12-14T12:00:00Z")) ==
          at("2026-12-14T13:10:00Z"));
}

TEST_CASE("usage limits: only far resets are waits", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    CHECK_FALSE(usage_limit_reset(
        Error{.status = 503, .body = R"({"resetAt":"2026-12-14T13:00:00Z"})"}, now));
    CHECK_FALSE(usage_limit_reset(Error{.status = 429, .headers = {{"retry-after", "5"}}}, now));
    CHECK_FALSE(usage_limit_reset(Error{.status = 429, .body = "usage limit reached"}, now));
    // An empty balance: no clock fills it, whatever a header says.
    CHECK_FALSE(usage_limit_reset(Error{.status = 429,
                                        .body = R"({"error":{"code":"1113"}})",
                                        .headers = {{"retry-after", "3600"}}},
                                  now));

    CHECK(usage_limit_reset(Error{.status = 429, .headers = {{"retry-after", "3600"}}}, now) ==
          at("2026-12-14T13:00:00Z"));
    // A 529 (overloaded) with a long reset is a wait too: fail over instead of sleeping an hour.
    CHECK(usage_limit_reset(Error{.status = 529, .headers = {{"retry-after", "3600"}}}, now) ==
          at("2026-12-14T13:00:00Z"));
    CHECK_FALSE(usage_limit_reset(Error{.status = 529, .headers = {{"retry-after", "5"}}}, now));
    CHECK(usage_limit_reset(
              Error{.status = 429,
                    .body = R"({"error":{"details":[{"reset_at":"2026-12-14T13:00:00Z"}]}})"},
              now) == at("2026-12-14T13:00:00Z"));
    CHECK(usage_limit_reset(Error{.status = 402, .body = R"({"resets_at":1797253200})"}, now) ==
          at("2026-12-14T13:00:00Z"));
    CHECK(usage_limit_reset(Error{.status = 429, .body = R"({"resetAt":1797253200000})"}, now) ==
          at("2026-12-14T13:00:00Z")); // milliseconds
    // A short Retry-After next to a body naming the quota reset: the quota decides.
    CHECK(usage_limit_reset(Error{.status = 429,
                                  .body = R"({"resetAt":"2026-12-14T13:00:00Z"})",
                                  .headers = {{"retry-after", "5"}}},
                            now) == at("2026-12-14T13:00:00Z"));
    // JSON whose only reset is in the message text.
    CHECK(usage_limit_reset(Error{.status = 429,
                                  .body = R"({"error":{"message":"usage limit reached, resets at )"
                                          R"(2026-12-14T13:00:00Z"}})"},
                            now) == at("2026-12-14T13:00:00Z"));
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

TEST_CASE("usage limits: every exhausted window counts, the latest reset wins",
          "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    CHECK(usage_limit_reset(Error{.status = 429,
                                  .headers = {{"x-ratelimit-limit-requests", "10"},
                                              {"x-ratelimit-remaining-requests", "0"},
                                              {"x-ratelimit-reset-requests", "1s"},
                                              {"x-ratelimit-limit-tokens", "1000"},
                                              {"x-ratelimit-remaining-tokens", "0"},
                                              {"x-ratelimit-reset-tokens", "1h"}}},
                            now) == at("2026-12-14T13:00:00Z"));
}

TEST_CASE("time parsers: dates SystemTime cannot hold are refused", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    CHECK_FALSE(parse_rfc3339("2400-01-01T00:00:00Z").has_value());
    CHECK_FALSE(parse_rfc3339("1700-01-01T00:00:00Z").has_value());
    CHECK_FALSE(
        retry_after(std::vector<lol::net::Header>{{"retry-after", "Fri, 01 Jan 1700 00:00:00 GMT"}},
                    now)
            .has_value());
    CHECK_FALSE(usage_limit_reset(
        Error{.status = 429, .body = R"({"resetAt":"2400-01-01T00:00:00Z"})"}, now));
    // An unusable millisecond hint falls back to Retry-After.
    CHECK(retry_after(
              std::vector<lol::net::Header>{{"retry-after-ms", "-1"}, {"retry-after", "3600"}},
              now) == std::chrono::milliseconds{3600000});
}

TEST_CASE("usage limits: z.ai's reset is Beijing time, though it does not say so",
          "[provider][fuel]") {
    // Failure first: no reset was read, so a five-hour window was asked again every few minutes.
    const auto window = fixture("zai/429-window.http");
    Error error{.kind = ErrorKind::http, .status = 429, .body = window.body};
    CHECK(usage_limit_reset(error, at("2026-12-14T12:00:00Z")) == at("2026-12-14T13:00:00Z"));
    error.body = R"({"error":{"code":"1316","message":"Usage limit reached for the past 5 hours. )"
                 R"(Insufficient balance for extra usage. Resets at 2026-12-14 21:00:00."}})";
    CHECK(usage_limit_reset(error, at("2026-12-14T12:00:00Z")) == at("2026-12-14T13:00:00Z"));
}

TEST_CASE("usage limits: a reset is read as it is written, and one lol cannot read is none",
          "[provider][fuel]") {
    const auto noon = at("2026-12-14T12:00:00Z");
    const auto reset = [&](std::string_view when) {
        const Error error{.kind = ErrorKind::http,
                          .status = 429,
                          .body = std::format("Usage limit reached, resets at {}", when)};
        return usage_limit_reset(error, noon);
    };
    const auto one = noon + std::chrono::hours{1};
    for (const auto* when : {"2026-12-14T13:00:00Z.",
                             "2026-12-14 13:00:00Z.",
                             "2026-12-14 13:00:00 UTC",
                             "2026-12-14 15:00:00+02:00",
                             "2026-12-14 21:00:00.", // z.ai says no zone and means Beijing
                             "2026-12-14 21:00:00;"}) {
        CAPTURE(when);
        CHECK(reset(when) == one);
    }
    for (const auto* when : {"2026-12-14 13:00:00.250Z",
                             "2026-12-14 13:00:00.25 UTC",
                             "2026-12-14 15:00:00.250+02:00",
                             "2026-12-14 21:00:00.250"}) {
        CAPTURE(when);
        CHECK(reset(when) == one + milliseconds{250});
    }
    // A zone this does not know is no reason to guess one: the retries go on as without a time.
    for (const auto* when :
         {"2026-12-14 21:00:00 PST", "2026-12-14 21:00:00 +0800", "2026-12-14 21:00:00+0800"}) {
        CAPTURE(when);
        CHECK_FALSE(reset(when).has_value());
    }
}

TEST_CASE("fuel gauge", "[provider][fuel]") {
    const auto now = at("2026-12-14T12:00:00Z");
    FuelGauge g;
    CHECK_FALSE(g.reading("x").has_value());
    CHECK_FALSE(g.exhausted_until("x", "m", now).has_value());
    g.update("x",
             FuelReading{.label = "pool 0/2 ready",
                         .reset_at = now + std::chrono::hours{1},
                         .exhausted = true});
    CHECK(g.exhausted_until("x", "m", now) == now + std::chrono::hours{1});
    CHECK_FALSE(
        g.exhausted_until("x", "m", now + std::chrono::hours{2}).has_value()); // reset passed
    g.mark_exhausted("y", "m", now + std::chrono::minutes{5});
    CHECK(g.exhausted_until("y", "m", now) == now + std::chrono::minutes{5});
    CHECK_FALSE(g.exhausted_until("y", "other", now).has_value()); // served by other accounts
}

TEST_CASE("fuel fetches", "[provider][fuel]") {
    FakeTransport t;
    const Endpoint openrouter{
        .name = "openrouter", .base_url = "https://openrouter.ai/api/v1", .key = "k"};
    const Endpoint router{.name = "mar", .base_url = "https://router.example.test", .key = "k"};

    t.push(response(401, "no"));
    const auto refused = run(read_account(t, openrouter));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().status == 401);

    t.push(response(200, R"({"data":{"limit":10,"limit_remaining":5}})"));
    const auto key = run(read_account(t, openrouter));
    REQUIRE(key.has_value());
    CHECK(must(*key).label == "$5.00 of $10 left");
    CHECK(t.requests.back().url == "https://openrouter.ai/api/v1/key");

    t.push(response(200, R"({"data":[{"id":"claude","accounts":1,"available":1}]})"));
    const auto pool = run(read_account(t, router));
    REQUIRE(pool.has_value());
    CHECK(must(*pool).label == "pool 1/1 ready");
    CHECK(t.requests.back().url == "https://router.example.test/v1/providers");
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
                g.mark_exhausted(name, "m", now + std::chrono::seconds{i + 1});
                (void)g.exhausted_until(name, "m", now);
                (void)g.reading(name);
            }
        });
    }
    threads.clear(); // joins
    CHECK(g.exhausted_until("p0", "m", now).has_value());
    CHECK(g.exhausted_until("p1", "m", now).has_value());
}
