// What a reply cost when the server says so (OpenRouter's `usage.cost`), against the list price.

#include "lol/provider/catalog.hpp"
#include "lol/provider/router.hpp"

#include "support/provider_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

constexpr std::string_view kOpenRouter = "https://openrouter.ai/api/v1";

class Records final : public RouterListener {
public:
    std::vector<UsageRecord> usage;

    void on_usage(const UsageRecord& record) override { usage.push_back(record); }

    void on_park(const Park& /*park*/) override {}

    void on_failover(const Error& /*error*/, const Target& /*next*/) override {}
};

// The record of one reply, by a model whose list says 1, 2 and (cached) 0.1 USD per million.
UsageRecord record_of(std::string_view base,
                      Dialect dialect,
                      lol::net::Response reply,
                      bool priced = true,
                      bool whole = true) {
    FakeTransport transport;
    MemoryKv kv;
    FakeClock clock;
    FuelGauge gauge;
    Records records;
    Catalog catalog(transport, kv, clock);
    Endpoint endpoint{.name = "p",
                      .base_url = std::string{base},
                      .key = "k",
                      .dialect = dialect,
                      .quirks = quirks_for_host(host_of(base))};
    if (priced) {
        transport.push(response(
            200,
            R"({"data":[{"id":"glm","pricing":{"prompt":"0.000001","completion":"0.000002",)"
            R"("input_cache_read":"0.0000001"}}]})"));
        transport.push(response(200, "{}")); // models.dev
        REQUIRE(run(catalog.models(endpoint)).has_value());
    }
    Provider provider(endpoint, {.transport = transport});
    auto router =
        Router::create({{&provider, "glm"}},
                       {.clock = clock, .gauge = gauge, .catalog = &catalog, .listener = &records});
    REQUIRE(router.has_value());
    transport.push(std::move(reply));
    RecordingSink sink;
    REQUIRE(run(router->stream(Request{.model = "ignored",
                                       .messages = {Message{.parts = {Text{"hi"}}}},
                                       .agent = "main"},
                               sink))
                .has_value() == whole);
    REQUIRE(records.usage.size() == 1);
    return records.usage.front();
}

// A Chat reply of 1 000 fresh tokens in and 100 out, with these fields more in its usage.
lol::net::Response chat_reply(std::string_view more) {
    return response(
        200,
        std::format(
            R"(data: {{"choices":[{{"index":0,"delta":{{"content":"hi"}},"finish_reason":"stop"}}],)"
            R"("usage":{{"prompt_tokens":1000,"completion_tokens":100{}}}}})"
            "\n\ndata: [DONE]\n\n",
            more),
        {{"content-type", "text/event-stream"}});
}

constexpr double kList = ((1000 * 1.0) + (100 * 2.0)) / 1e6; // of chat_reply()

auto usd(double v) {
    return Catch::Matchers::WithinAbs(v, 1e-12);
}

} // namespace

TEST_CASE("cost: a cost the reply does not say is the list's", "[provider][cost]") {
    for (const auto* more :
         {"",
          R"(,"cost":null)",
          R"(,"cost":-1)",
          R"(,"cost":{"total":3})",
          // The user's own upstream key: a fee of 0, and what the upstream took is not said.
          R"(,"cost":0,"is_byok":true,"cost_details":{"upstream_inference_cost":null})"}) {
        CAPTURE(more);
        const auto record = record_of(kOpenRouter, Dialect::openai_chat, chat_reply(more));
        CHECK_THAT(must(record.cost_usd), usd(kList));
        CHECK_THAT(must(record.ceiling_usd), usd(kList));
    }
}

TEST_CASE("cost: a reported 0 is what the reply cost, for the cap too", "[provider][cost]") {
    // Failure first: it was counted at the list price, so a cap could end a run that cost nothing.
    for (const auto* more :
         {R"(,"cost":0)",
          R"(,"cost":0,"is_byok":false,"cost_details":{"upstream_inference_cost":null})"}) {
        CAPTURE(more);
        const auto record = record_of(kOpenRouter, Dialect::openai_chat, chat_reply(more));
        CHECK(record.cost_usd == 0.0);
        CHECK(record.ceiling_usd == 0.0);
        CHECK_FALSE(record.estimated);
    }
}

TEST_CASE("cost: a 0 at the start of a reply is no bill yet", "[provider][cost]") {
    // Cut before its last count: what came is estimated, never taken for free.
    const auto record = record_of(
        kOpenRouter,
        Dialect::anthropic,
        response(200,
                 "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":1000,"
                 "\"output_tokens\":0,\"cost\":0}}}\n\n"
                 "data: {\"type\":\"content_block_start\",\"index\":0,"
                 "\"content_block\":{\"type\":\"text\",\"text\":\"Hel\"}}\n\n",
                 {{"content-type", "text/event-stream"}}),
        true,
        false);
    CHECK(record.estimated);
    CHECK(must(record.cost_usd) >= 0.001);
}

TEST_CASE("cost: a cost said before the reply ended is no bill", "[provider][cost]") {
    // Failure first: a 0 in a first chunk made a reply free that lol stopped reading, or that was
    // cut off, and --max-cost did not count it.
    for (const bool runaway : {true, false}) {
        CAPTURE(runaway);
        std::string body =
            R"(data: {"choices":[{"index":0,"delta":{"content":"ha"}}],)"
            R"("usage":{"prompt_tokens":1000,"completion_tokens":0,"cost":0,"is_byok":false}})"
            "\n\n";
        for (int i = 0; runaway && i < 3000; ++i) {
            body += "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"ha\"}}]}\n\n";
        }
        const auto record =
            record_of(kOpenRouter,
                      Dialect::openai_chat,
                      response(200, std::move(body), {{"content-type", "text/event-stream"}}),
                      true,
                      runaway);
        CHECK(record.estimated);
        CHECK(record.usage.in == 1000); // the count it said stands
        CHECK(record.usage.out > 0);
        CHECK(must(record.cost_usd) > 0.001);
        CHECK(must(record.ceiling_usd) > 0.001);
    }
}

TEST_CASE("cost: another server's `cost` is in a unit lol does not know", "[provider][cost]") {
    const auto record = record_of(
        "https://router.example.com/v1", Dialect::openai_chat, chat_reply(R"(,"cost":7)"));
    CHECK_THAT(must(record.cost_usd), usd(kList));
}

TEST_CASE("cost: what OpenRouter charged is the cost, in every format", "[provider][cost]") {
    // Failure first: seen live, $0.004495 by the list where $0.003576 was billed: the host that
    // answered asks less than the list says.
    struct Case {
        const char* fixture;
        Dialect dialect;
    };

    for (const auto& c : {Case{"openrouter/cost_chat.sse", Dialect::openai_chat},
                          Case{"openrouter/cost_anthropic.sse", Dialect::anthropic},
                          Case{"openrouter/cost_responses.sse", Dialect::openai_responses}}) {
        CAPTURE(c.fixture);
        const auto record = record_of(kOpenRouter, c.dialect, fixture(c.fixture));
        CHECK(record.usage.in == 530);
        CHECK(record.usage.cache_read == 8960);
        CHECK(record.usage.out == 210);
        CHECK_THAT(must(record.cost_usd), usd(0.003576));
        CHECK_THAT(must(record.ceiling_usd), usd(0.003576)); // --max-cost counts the bill
        CHECK_FALSE(record.estimated);
        // Known also for a model no list prices.
        const auto unlisted = record_of(kOpenRouter, c.dialect, fixture(c.fixture), false);
        CHECK_THAT(must(unlisted.cost_usd), usd(0.003576));
        CHECK_THAT(must(unlisted.ceiling_usd), usd(0.003576));
    }
}

TEST_CASE("cost: with the user's own upstream key, OpenRouter's fee is not the whole of it",
          "[provider][cost]") {
    const auto check_cost = [](std::string_view more, double expected) {
        CAPTURE(more);
        const auto record = record_of(kOpenRouter, Dialect::openai_chat, chat_reply(more));
        CHECK_THAT(must(record.cost_usd), usd(expected));
        CHECK_THAT(must(record.ceiling_usd), usd(expected));
    };
    check_cost(R"(,"cost":0.05,"is_byok":true,"cost_details":{"upstream_inference_cost":1.0})",
               1.05);
    // No fee inside the free allowance: the upstream still charges.
    check_cost(R"(,"cost":0,"is_byok":true,"cost_details":{"upstream_inference_cost":1.0})", 1.0);
    // An absent or unusable upstream charge leaves only the fee, so use the list price.
    check_cost(R"(,"cost":0.00006,"is_byok":true)", kList);
    check_cost(R"(,"cost":0.00006,"is_byok":true,"cost_details":{})", kList);
    for (const auto* upstream : {"null", "0", "-1", R"("unknown")", R"("inf")"}) {
        const auto more = std::format(R"(,"cost":0.00006,"is_byok":true,)"
                                      R"("cost_details":{{"upstream_inference_cost":{}}})",
                                      upstream);
        check_cost(more, kList);
    }
    // The flag left out, as in the docs' Chat example: an upstream part above the cost says it.
    check_cost(R"(,"cost":0.05,"cost_details":{"upstream_inference_cost":1.0})", 1.05);
    // OpenRouter's own key: the upstream's price is inside the cost, not beside it.
    check_cost(R"(,"cost":1.0,"is_byok":false,"cost_details":{"upstream_inference_cost":1.0})",
               1.0);
    check_cost(R"(,"cost":0.05,"is_byok":false,"cost_details":{"upstream_inference_cost":1.0})",
               0.05);
}

TEST_CASE("cost: a sum of calls has a billed cost only when each of them had one",
          "[provider][cost]") {
    Usage sum{.in = 1, .cost_usd = 0.5};
    sum += Usage{.in = 2, .cost_usd = 0.25};
    CHECK(sum == Usage{.in = 3, .cost_usd = 0.75});
    sum += Usage{.in = 1};
    CHECK(sum == Usage{.in = 4});
}
