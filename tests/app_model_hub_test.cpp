// ModelHub against a router that speaks both formats (OpenRouter): which dialect each model gets,
// where prices come from, and that --max-cost still refuses what has none.

#include "lol/app/model_hub.hpp"
#include "lol/app/observers.hpp"
#include "lol/config/refs.hpp"
#include "lol/provider/probe.hpp"

#include "support/provider_fakes.hpp"

#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol;
using namespace lol::provider::testing;

namespace {

// GET https://openrouter.ai/api/v1/models as it answered on 2026-12-16, trimmed to three models.
constexpr std::string_view kList = R"json({"data":[
  {"id":"z-ai/glm-5.3","canonical_slug":"z-ai/glm-5.3-20260816","name":"Z.ai: GLM 5.3",
   "created":1787086655,"context_length":1048576,
   "pricing":{"prompt":"0.0000000697","completion":"0.0000014",
              "input_cache_read":"0.0000000689"},
   "top_provider":{"context_length":1048576,"max_completion_tokens":943718,"is_moderated":false},
   "supported_parameters":["max_tokens","reasoning","tools"]},
  {"id":"z-ai/glm-5.3:free","canonical_slug":"z-ai/glm-5.3-20260816",
   "name":"Z.ai: GLM 5.3 (free)","created":1787086655,"context_length":1048576,
   "pricing":{"prompt":"0","completion":"0"},"supported_parameters":["tools"]},
  {"id":"anthropic/claude-test","name":"Anthropic: Claude Test","created":1790000000,
   "context_length":200000,"pricing":{"prompt":"0.000003","completion":"0.000015"}}],
  "total_count":3,"links":{"next":null}})json";

// The same address asked with an `anthropic-version` header: other ids, no prices.
constexpr std::string_view kAnthropicView = R"json({"data":[
  {"id":"anthropic/z-ai/glm-5.3[1m]","type":"model","display_name":"Z.ai: GLM 5.3",
   "created_at":"2026-08-18T18:57:35+00:00","max_input_tokens":1048576,"max_tokens":943718,
   "capabilities":null}],
  "has_more":false,"first_id":"anthropic/z-ai/glm-5.3[1m]",
  "last_id":"anthropic/z-ai/glm-5.3[1m]"})json";

constexpr std::string_view kBase = "https://openrouter.ai/api/v1";

// Answers by path and headers, as the router does, instead of by a script.
class OpenRouter final : public provider::Transport {
public:
    std::vector<net::Request> requests;
    bool lists = true;
    bool hangs = false; // the list never comes
    std::chrono::milliseconds slow{0};

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) override {
        const bool anthropic = has(request, "anthropic-version");
        const std::string url = request.url;
        requests.push_back(std::move(request));
        if (url.contains("models.dev")) {
            co_return response(503, "down"); // every price below is the router's own
        }
        if (url.contains("/models")) {
            if (hangs) {
                boost::asio::steady_timer forever(co_await boost::asio::this_coro::executor,
                                                  std::chrono::minutes{1});
                co_await forever.async_wait(boost::asio::use_awaitable);
            }
            if (slow.count() > 0) {
                boost::asio::steady_timer late(co_await boost::asio::this_coro::executor, slow);
                co_await late.async_wait(boost::asio::use_awaitable);
            }
            co_return lists ? response(200, std::string{anthropic ? kAnthropicView : kList})
                            : response(503, "busy");
        }
        co_return response(200, R"({"type":"message","content":[{"type":"text","text":"h"}]})");
    }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request request, std::function<bool(std::span<const char>)> on_chunk) override {
        requests.push_back(std::move(request));
        auto reply = fixture("openrouter/text.sse");
        (void)on_chunk(std::span<const char>(reply.body.data(), reply.body.size()));
        reply.body.clear();
        co_return reply;
    }

    static bool has(const net::Request& request, std::string_view header) {
        return std::ranges::any_of(request.headers,
                                   [&](const auto& h) { return h.name == header; });
    }
};

struct Usage final : provider::RouterListener {
    std::vector<provider::UsageRecord> records;

    void on_usage(const provider::UsageRecord& record) override { records.push_back(record); }

    void on_park(provider::SystemTime /*until*/) override {}

    void on_failover(const provider::Error& /*error*/, const provider::Target& /*next*/) override {}
};

struct Rig {
    OpenRouter net;
    MemoryKv kv;
    FakeClock clock;
    provider::FuelGauge gauge;
    provider::Catalog catalog{net, kv, clock};
    Usage usage;
    config::KeyResolver keys{[](std::string_view) -> std::optional<std::string> { return {}; }, {}};

    app::ModelHub hub(bool priced_only) {
        return app::ModelHub{{config::Provider{.name = "openrouter",
                                               .profile = "",
                                               .url = std::string{kBase},
                                               .key = "not-a-key"}},
                             keys,
                             app::HubDeps{.transport = net,
                                          .cache = kv,
                                          .clock = clock,
                                          .gauge = gauge,
                                          .catalog = catalog,
                                          .listener = &usage,
                                          .priced_only = priced_only}};
    }
};

std::expected<provider::Message, provider::Error> ask(app::ModelHub& hub, std::string model) {
    provider::Request request;
    request.model = std::move(model);
    request.max_tokens = 10;
    RecordingSink sink;
    return run(hub.stream(request, sink));
}

} // namespace

TEST_CASE("hub: a router that speaks both lists plain ids with prices", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    const auto models = run(hub.models("openrouter"));
    REQUIRE(models.has_value());
    const auto glm = std::ranges::find(*models, "z-ai/glm-5.3", &provider::ModelInfo::id);
    REQUIRE(glm != models->end());
    REQUIRE(glm->pricing.has_value());
    CHECK_THAT(must(glm->pricing).out, Catch::Matchers::WithinRel(1.4, 1e-9));

    // The plain ref resolves to itself, not to the free or another variant.
    std::vector<config::CatalogModel> ids;
    for (const auto& m : *models) {
        ids.push_back({.id = m.id, .created = m.created});
    }
    const std::vector<config::CatalogProvider> catalog{
        {.name = "openrouter", .profile = "", .url = std::string{kBase}, .models = ids}};
    const auto found = config::resolve("z-ai/glm-5.3", catalog, "");
    REQUIRE(found.has_value());
    CHECK(found->ref() == "openrouter/z-ai/glm-5.3");

    const auto glm_at = run(hub.endpoint("openrouter", "z-ai/glm-5.3"));
    REQUIRE(glm_at.has_value());
    CHECK(glm_at->dialect == provider::Dialect::openai_chat);
    const auto claude_at = run(hub.endpoint("openrouter", "anthropic/claude-test"));
    REQUIRE(claude_at.has_value());
    CHECK(claude_at->dialect == provider::Dialect::anthropic);
}

TEST_CASE("hub: an answer cached by a version that probed wrongly is not used", "[app][provider]") {
    Rig r;
    // The key and the value as that version wrote them.
    r.kv.put(std::format("probe:openrouter:{}", provider::endpoint_identity(kBase)),
             R"({"anthropic":true,"openai_chat":false,"openai_responses":false})");
    r.kv.put(std::format("catalog:openrouter:{}", provider::endpoint_identity(kBase)),
             std::format(
                 R"({{"fetched_at":{},"models":[{{"id":"anthropic/z-ai/glm-5.3[1m]"}}]}})",
                 std::chrono::duration_cast<std::chrono::seconds>(r.clock.now().time_since_epoch())
                     .count()));
    auto hub = r.hub(false);
    const auto at = run(hub.endpoint("openrouter", "z-ai/glm-5.3"));
    REQUIRE(at.has_value());
    CHECK(at->dialect == provider::Dialect::openai_chat);
    // Nor is the priceless list that went with it, though it is still fresh.
    REQUIRE(run(hub.models("openrouter")).has_value());
    const auto glm = r.catalog.find("openrouter", "z-ai/glm-5.3");
    REQUIRE(glm.has_value());
    CHECK(must(glm).pricing.has_value());
}

TEST_CASE("hub: --max-cost runs a priced model and refuses one without a price",
          "[app][provider]") {
    Rig r;
    auto hub = r.hub(true);
    CHECK(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    REQUIRE(r.usage.records.size() == 1);
    CHECK(r.usage.records[0].cost_usd.has_value());

    const auto before = r.net.requests.size();
    const auto refused = ask(hub, "openrouter/z-ai/glm-unlisted");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("the price of openrouter/z-ai/glm-unlisted is unknown"));
    for (auto i = before; i < r.net.requests.size(); ++i) {
        CHECK(r.net.requests[i].method == net::Method::get); // refused before anything was paid
    }
}

TEST_CASE("hub: an exact ref has a cost without --max-cost", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    REQUIRE(r.usage.records.size() == 1);
    CHECK(r.usage.records[0].cost_usd.has_value());
    const auto before = r.net.requests.size();
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(r.net.requests.size() == before + 1); // listed once
}

TEST_CASE("hub: two that ask for limits while the list loads both get them", "[app][provider]") {
    using namespace boost::asio::experimental::awaitable_operators;
    Rig r;
    r.net.slow = std::chrono::milliseconds{50};
    auto hub = r.hub(false);
    const auto [first, second] = run(hub.limits("openrouter/z-ai/glm-5.3") &&
                                     hub.limits("openrouter/anthropic/claude-test"));
    CHECK(first.window == 1048576);
    CHECK(second.window == 200000);
    CHECK(std::ranges::count_if(r.net.requests, [](const auto& q) {
              return q.url == std::string{kBase} + "/models";
          }) <= 2); // one listing and the probe, not a listing each
}

TEST_CASE("hub: a list that fails leaves the cost unknown and the turn running",
          "[app][provider]") {
    Rig r;
    r.kv.put(provider::probe_cache_key("openrouter", kBase),
             R"({"anthropic":true,"openai_chat":true,"openai_responses":false})");
    r.net.lists = false;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    REQUIRE(r.usage.records.size() == 1);
    CHECK_FALSE(r.usage.records[0].cost_usd.has_value());
}

TEST_CASE("hub: a list that never comes does not fail the turn", "[app][provider][slow]") {
    Rig r;
    r.kv.put(provider::probe_cache_key("openrouter", kBase),
             R"({"anthropic":true,"openai_chat":true,"openai_responses":false})");
    r.net.hangs = true;
    auto hub = r.hub(false);
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds{20});
    REQUIRE(r.usage.records.size() == 1);
    CHECK_FALSE(r.usage.records[0].cost_usd.has_value());
}

TEST_CASE("ledger: a reply of unknown cost blanks the total and still counts toward the cap",
          "[app]") {
    int tripped = 0;
    app::Ledger ledger{1.0, [&tripped](double) { ++tripped; }, {}};
    ledger.on_usage({.usage = {.in = 10}, .cost_usd = 0.25, .ceiling_usd = 0.25});
    CHECK(ledger.totals().cost_usd == 0.25);
    // Cached tokens without a listed price: at most $0.80, shown as unknown.
    ledger.on_usage({.usage = {.cache_read = 10}, .cost_usd = {}, .ceiling_usd = 0.8});
    CHECK_FALSE(ledger.totals().cost_usd.has_value());
    CHECK(tripped == 1);
    ledger.on_usage({.usage = {.in = 10}, .cost_usd = 0.25, .ceiling_usd = 0.25});
    CHECK_FALSE(ledger.totals().cost_usd.has_value()); // a part never passes for the whole
    CHECK(tripped == 1);
}

TEST_CASE("ledger: what is left of the cap goes by what the cap counts", "[app]") {
    app::Ledger ledger{1.0, {}, {}};
    CHECK(ledger.left_usd() == 1.0);
    ledger.on_usage({.usage = {.cache_read = 10}, .cost_usd = {}, .ceiling_usd = 0.75});
    CHECK(ledger.left_usd() == 0.25);
    CHECK_FALSE(app::Ledger{{}, {}, {}}.left_usd());
}
