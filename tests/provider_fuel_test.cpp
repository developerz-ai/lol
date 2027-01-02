#include "lol/provider/fuel.hpp"
#include "lol/provider/provider.hpp"

#include "support/provider_fakes.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <limits>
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
    g.update("router",
             FuelReading{.label = "pool 4/5 ready",
                         .account = true,
                         .sources = {PoolSource{.id = "zai", .accounts = 5, .ready = 4}}});
    g.update("router", FuelReading{.label = "17% left"});
    CHECK(must(g.reading("router")).sources.size() == 1);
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

TEST_CASE("a gateway's providers, one by one: what each can do, and when it is back",
          "[provider][fuel]") {
    // The answer of a router that says neither billing, windows nor usage.
    const auto r = must(reading_from_router_providers(R"({"object":"list","data":[
      {"id":"anthropic-oauth","accounts":1,"available":0,"active":0,"disabled":0,"cooling_down":0,
       "exhausted":0,"needs_reauth":1,"cooling":[]},
      {"id":"openai-oauth","accounts":6,"available":4,"active":2,"disabled":1,"cooling_down":2,
       "exhausted":1,"needs_reauth":0,
       "cooling":[{"cooldown_until":"2026-12-14T16:00:00.000Z","reason":"quota-window-spent",
                   "window":"seven_day","reset_source":"provider-reported"},
                  {"cooldown_until":"2026-12-14T14:05:00.000Z","reason":"cooling-down",
                   "window":null,"reset_source":null}]},
      {"id":"zai","accounts":1,"available":1,"active":0,"disabled":0,"cooling_down":1,
       "exhausted":0,"needs_reauth":0,
       "cooling":[{"cooldown_until":null,"reason":"cooling-down","window":null,
                   "reset_source":null}]}]})"));
    CHECK(r.label == "pool 5/8 ready, 1 needs login"); // a cooling account counts, as before
    CHECK(r.reset_at == at("2026-12-14T14:05:00Z"));
    REQUIRE(r.sources.size() == 3);
    CHECK(r.sources[0] == PoolSource{.id = "anthropic-oauth", .accounts = 1, .needs_login = 1});
    CHECK(r.sources[1] == PoolSource{.id = "openai-oauth",
                                     .accounts = 6,
                                     .ready = 2,
                                     .cooling = 2,
                                     .exhausted = 1,
                                     .disabled = 1,
                                     .back_at = at("2026-12-14T14:05:00Z")});
    CHECK(r.sources[2] == PoolSource{.id = "zai", .accounts = 1, .cooling = 1}); // no end stated

    // Before 2026-11-18 a router counted no states: what it calls available is ready.
    const auto older = must(
        reading_from_router_providers(R"({"data":[{"id":"zai","accounts":3,"available":2}]})"));
    CHECK(older.sources == std::vector{PoolSource{.id = "zai", .accounts = 3, .ready = 2}});
}

TEST_CASE("a gateway's providers: billing, windows and what the key used today",
          "[provider][fuel]") {
    const auto r = must(reading_from_router_providers(R"({"object":"list","data":[
      {"id":"anthropic-oauth","accounts":3,"available":3,"active":3,"cooling":[],
       "billing":{"subscription":2,"metered":1,"free":0},
       "windows":[{"window":"five_hour","accounts":2,"used":0.38,"resets_at":"2026-12-14T14:05:00Z"},
                  {"window":"seven_day","accounts":2,"used":1,"resets_at":null},
                  {"window":"seven_day_opus","accounts":1,"used":0,"resets_at":null}],
       "usage":{"since":"2026-12-14T00:00:00Z","requests":41,"tokens":1240000,"cost_usd":3.1}},
      {"id":"kilo","accounts":1,"available":1,"active":1,"cooling":[],
       "billing":{"subscription":0,"metered":0,"free":1},"windows":[],
       "usage":{"since":"2026-12-14T00:00:00Z","requests":0,"tokens":0,"cost_usd":null}},
      {"id":"openrouter","accounts":2,"available":2,"active":2,"cooling":[],
       "billing":{"subscription":1,"metered":1,"free":0},"usage":null},
      {"id":"zai","accounts":1,"available":1,"active":1,"cooling":[],
       "billing":{"subscription":1,"metered":0,"free":0},"windows":[],
       "usage":{"since":"2026-12-14T00:00:00Z","requests":7,"tokens":900,"cost_usd":0}}]})"));
    REQUIRE(r.sources.size() == 4);
    const auto& claude = r.sources[0];
    CHECK(claude.billing == "subscription");
    REQUIRE(claude.windows.size() == 3); // in the router's order
    CHECK(claude.windows[0] ==
          PoolWindow{.name = "five_hour", .used = 0.38, .resets_at = at("2026-12-14T14:05:00Z")});
    CHECK(claude.windows[1] == PoolWindow{.name = "seven_day", .used = 1.0});
    CHECK(claude.windows[2] == PoolWindow{.name = "seven_day_opus"});
    CHECK(must(claude.usage) == PoolUsage{.requests = 41, .tokens = 1'240'000, .cost_usd = 3.1});
    CHECK_FALSE(claude.back_at.has_value()); // a window's reset is no cooldown

    const auto& kilo = r.sources[1];
    CHECK(kilo.billing == "free");
    CHECK(kilo.windows.empty());
    CHECK(must(kilo.usage) == PoolUsage{});        // nothing yet is a number, not an unknown
    CHECK(r.sources[2].billing == "subscription"); // as many of each: the router's own order
    CHECK_FALSE(r.sources[2].usage.has_value());
    CHECK(must(r.sources[3].usage).cost_usd == 0.0); // a plan's: known, and not the null above
}

TEST_CASE("a gateway's providers: what a server may get wrong is left out, never made up",
          "[provider][fuel]") {
    const auto source = [](std::string_view fields) {
        const auto r = must(reading_from_router_providers(std::format(
            R"({{"data":[{{"id":"zai","accounts":2,"available":2,"active":2,{}}}]}})", fields)));
        REQUIRE(r.sources.size() == 1);
        CHECK(r.label == "pool 2/2 ready");
        return r.sources.front();
    };
    const PoolSource plain{.id = "zai", .accounts = 2, .ready = 2};
    for (const auto* fields : {R"("billing":null,"windows":null,"usage":null)",
                               R"("billing":"metered","windows":{},"usage":[1])",
                               R"("billing":{},"windows":[],"usage":{})",
                               R"("billing":{"metered":"2","free":-1,"subscription":0})",
                               R"("windows":[null,7,{},{"window":"five_hour"},{"used":0.5},
                                  {"window":7,"used":0.5},{"window":"five_hour","used":null},
                                  {"window":"five_hour","used":"nan"}])",
                               R"("usage":{"requests":5})", // half of it is no reading
                               R"("usage":{"requests":5,"tokens":null,"cost_usd":1})",
                               R"("cooling":null)",
                               R"("cooling":[null,{"cooldown_until":7},{"cooldown_until":"soon"}])",
                               R"("disabled":-3,"exhausted":"1","needs_reauth":null)"}) {
        CAPTURE(fields);
        CHECK(source(fields) == plain);
    }

    // Out of range: `used` is a share, a count is not negative, a cost is money.
    const auto wild = source(R"("windows":[
        {"window":"a window of next year","used":7,"resets_at":"tomorrow"},
        {"window":"five_hour","used":-0.2,"resets_at":12}],
      "usage":{"requests":-4,"tokens":9223372036854775807,"cost_usd":-1},
      "cooling_down":99999999999)");
    REQUIRE(wild.windows.size() == 2);
    CHECK(wild.windows[0] == PoolWindow{.name = "a window of next year", .used = 1.0});
    CHECK(wild.windows[1] == PoolWindow{.name = "five_hour", .used = 0.0});
    const auto usage = must(wild.usage);
    CHECK(usage.requests == 0);
    CHECK(usage.tokens > 0);
    CHECK(usage.tokens < std::numeric_limits<std::int64_t>::max() / 1000); // a sum of them holds
    CHECK_FALSE(usage.cost_usd.has_value());
    CHECK(wild.cooling > 0);
    CHECK_FALSE(must(source(R"("usage":{"requests":1,"tokens":1,"cost_usd":1e300})").usage)
                    .cost_usd.has_value()); // three hundred digits are no bill

    // A name is the server's word and reaches the screen: cut, at a whole character.
    std::string name;
    for (int i = 0; i < 100; ++i) {
        name += "é";
    }
    const auto named = must(reading_from_router_providers(std::format(
        R"({{"data":[{{"id":"{0}","accounts":1,"available":1,"billing":{{"{0}":1}},
            "windows":[{{"window":"{0}","used":0}}]}},{{"accounts":1,"available":1}}]}})",
        name)));
    CHECK(named.label == "pool 2/2 ready");
    REQUIRE(named.sources.size() == 1); // one without a name cannot be shown apart
    const auto& cut = named.sources.front();
    CHECK(cut.id.size() <= 64);
    CHECK(cut.id == name.substr(0, cut.id.size()));
    CHECK(cut.id.size() % 2 == 0);
    CHECK(cut.id == gateway_word(name)); // as the model list names it
    CHECK(cut.billing == cut.id);
    CHECK(cut.windows.at(0).name == cut.id);
}

TEST_CASE("a gateway's providers: what is left of a budget in dollars, never a made-up sum",
          "[provider][fuel]") {
    const auto window = [](std::string_view money) {
        const auto r = must(reading_from_router_providers(std::format(
            R"({{"data":[{{"id":"openrouter","accounts":1,"available":1,"windows":[
                {{"window":"spend_limit","accounts":1,"used":0.25{}}}]}}]}})",
            money)));
        return r.sources.at(0).windows.at(0);
    };
    const PoolWindow share{.name = "spend_limit", .used = 0.25};
    for (const auto* hostile : {"", // an older router
                                R"(,"limit_usd":null,"left_usd":null)",
                                R"(,"limit_usd":200)",
                                R"(,"left_usd":150)",
                                R"(,"limit_usd":"200","left_usd":"150")",
                                R"(,"limit_usd":200,"left_usd":-1)",
                                R"(,"limit_usd":-200,"left_usd":0)",
                                R"(,"limit_usd":0,"left_usd":0)",
                                R"(,"limit_usd":200,"left_usd":201)", // more than there was
                                R"(,"limit_usd":1e300,"left_usd":1)",
                                R"(,"limit_usd":1e999,"left_usd":1)",
                                R"(,"limit_usd":[200],"left_usd":{"usd":150})",
                                R"(,"limit_usd":true,"left_usd":false)"}) {
        CAPTURE(hostile);
        CHECK(window(hostile) == share);
    }
    // No JSON at all, so no reading: nothing is taken from half of it.
    CHECK_FALSE(reading_from_router_providers(
                    R"({"data":[{"id":"a","accounts":1,"windows":[{"window":"w","used":0.1,
                        "limit_usd":NaN,"left_usd":1}]}]})")
                    .has_value());

    const auto money = window(R"(,"limit_usd":200,"left_usd":150.5)");
    CHECK(money.limit_usd == 200.0);
    CHECK(money.left_usd == 150.5);
    CHECK(money.used == 0.25);
    CHECK(window(R"(,"limit_usd":200,"left_usd":0)").left_usd == 0.0);
}

TEST_CASE("a gateway's providers: no more is kept than a pool can have, and all is counted",
          "[provider][fuel]") {
    // Failure first: every reading() copied as many as fit into a body.
    std::string windows;
    for (int i = 0; i < 1000; ++i) {
        windows += std::format(R"({}{{"window":"w{}","used":0.5}})", i == 0 ? "" : ",", i);
    }
    std::string body = R"({"data":[)";
    for (int i = 0; i < 200; ++i) {
        body += std::format(R"({}{{"id":"p{}","accounts":2,"available":1,"windows":[{}]}})",
                            i == 0 ? "" : ",",
                            i,
                            i == 0 ? windows : "");
    }
    const auto r = must(reading_from_router_providers(body + "]}"));
    CHECK(r.label == "pool 200/400 ready");
    REQUIRE(r.sources.size() == 64);
    CHECK(r.sources.back().id == "p63");
    REQUIRE(r.sources.front().windows.size() == 16);
    CHECK(r.sources.front().windows.back().name == "w15");
}

TEST_CASE("a gateway's providers: a count no pool has does not overflow the sum",
          "[provider][fuel]") {
    // Failure first: two of these were a signed overflow.
    const auto r = must(reading_from_router_providers(R"({"data":[
      {"id":"a","accounts":9223372036854775807,"available":9223372036854775807},
      {"id":"b","accounts":9223372036854775807,"available":-5}]})"));
    CHECK(r.sources.at(0).accounts > 0);
    CHECK(r.sources.at(1).ready == 0);
    CHECK_FALSE(r.exhausted);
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

    // Another key under the same name starts anew; the other provider stays as it was.
    g.mark_exhausted("x", "m", now + std::chrono::hours{2});
    g.forget("x");
    g.forget("nobody");
    CHECK_FALSE(g.reading("x").has_value());
    CHECK_FALSE(g.exhausted_until("x", "m", now).has_value());
    CHECK(g.exhausted_until("y", "m", now).has_value());

    // The user wants to know: nobody is passed over, and what a pool had left is still shown.
    g.update("x",
             FuelReading{.label = "pool 0/2 ready",
                         .reset_at = now + std::chrono::hours{1},
                         .exhausted = true});
    g.ask_again();
    CHECK(g.asked_again() == 1);
    CHECK_FALSE(g.exhausted_until("x", "m", now).has_value());
    CHECK_FALSE(g.exhausted_until("y", "m", now).has_value());
    CHECK(must(g.reading("x")).label == "pool 0/2 ready");
    FakeClock clock; // a ring before the wait is not lost: the hour is not slept through
    CHECK(run(g.wait_until(clock, clock.now() + std::chrono::hours{1}, 0)));
    CHECK(clock.sleeps.empty());
    g.mark_exhausted("y", "m", now + std::chrono::hours{3}); // refused again: the new time
    CHECK(g.exhausted_until("y", "m", now) == now + std::chrono::hours{3});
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
    CHECK(sells_credit("https://eu.openrouter.ai/api/v1")); // a region of it
    CHECK_FALSE(sells_credit("https://notopenrouter.ai/api/v1"));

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

TEST_CASE("fuel gauge: one typed line wakes every agent that waits, on whatever thread",
          "[provider][fuel][concurrency]") {
    // The REPL's thread rings, the agents wait on the io threads. Once a round: an agent that it
    // does not reach would sit out the hour. So would all of them if a refusal from before it, a
    // 429 on its way then, were written down after it. Each round has a model of its own: the next
    // one's refusals come while this one's are looked for.
    constexpr int kAgents = 16;
    constexpr int kRounds = 200;
    SystemClock clock;
    FuelGauge g;
    std::atomic<int> asked = 0; // of all rounds together
    std::atomic<int> woken = 0;
    boost::asio::io_context io;
    const auto wait = [](FuelGauge& gauge,
                         Clock& time,
                         std::atomic<int>& before,
                         std::atomic<int>& after) -> boost::asio::awaitable<void> {
        for (int round = 0; round < kRounds; ++round) {
            const auto seen = gauge.asked_again();
            ++before;
            const auto until = time.now() + std::chrono::hours{1};
            gauge.mark_exhausted("x", std::to_string(round), until, {}, seen);
            if (co_await gauge.wait_until(time, until, seen)) {
                ++after;
            }
        }
    };
    for (int agent = 0; agent < kAgents; ++agent) { // each on a strand of its own, as a run's
        boost::asio::co_spawn(
            boost::asio::make_strand(io), wait(g, clock, asked, woken), boost::asio::detached);
    }
    std::vector<std::jthread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&io] { io.run(); });
    }
    const auto reaches = [](const std::atomic<int>& count, int all) {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds{20};
        while (count != all && std::chrono::steady_clock::now() < limit) {
            std::this_thread::yield();
        }
        return count == all;
    };
    int round = 0;
    while (round < kRounds && reaches(asked, kAgents * (round + 1))) {
        g.ask_again();
        if (!reaches(woken, kAgents * (round + 1)) ||
            g.exhausted_until("x", std::to_string(round), clock.now())) {
            break;
        }
        ++round;
    }
    io.stop();
    threads.clear(); // joins
    CHECK(round == kRounds);
    CHECK(woken == kAgents * kRounds);
}
