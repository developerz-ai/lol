// ModelHub against a router that speaks both formats (OpenRouter): which dialect each model gets,
// where prices come from, and that --max-cost still refuses what has none.

#include "lol/app/list_refresher.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/app/observers.hpp"
#include "lol/config/refs.hpp"
#include "lol/provider/probe.hpp"
#include "lol/ui/format.hpp"

#include "support/agent_fakes.hpp"
#include "support/provider_fakes.hpp"

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <chrono>
#include <deque>
#include <format>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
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
    std::deque<std::variant<net::Response, net::Error>> script; // replies before the good one
    std::string before_error; // what arrives before an error of the script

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
        if (!script.empty()) {
            auto next = std::move(script.front());
            script.pop_front();
            if (auto* error = std::get_if<net::Error>(&next)) {
                (void)on_chunk(before_error);
                co_return std::unexpected(std::move(*error));
            }
            reply = std::get<net::Response>(std::move(next));
            if (reply.status != 200) {
                co_return reply;
            }
        }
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
    agent::test::RecordingObserver seen;
    std::string key = "not-a-key";
    std::string printed = "token-1"; // by a `!command` key
    int renewed = 0;
    config::KeyResolver keys{
        [](std::string_view) -> std::optional<std::string> { return {}; },
        [this](std::string_view) -> std::expected<std::string, config::Error> { return printed; }};

    app::ModelHub hub(bool priced_only) {
        return app::ModelHub{
            {config::Provider{
                .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = key}},
            keys,
            app::HubDeps{.transport = net,
                         .cache = kv,
                         .clock = clock,
                         .gauge = gauge,
                         .catalog = catalog,
                         .listener = &usage,
                         .priced_only = priced_only,
                         .observer = &seen,
                         .on_new_key = [this] { ++renewed; }}};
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

namespace {

// What is cut after its first words.
net::Response cut_reply() {
    return response(200, "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Hel\"}}]}\n\n");
}

void down(Rig& r, int calls) {
    for (int i = 0; i < calls; ++i) {
        if (i % 2 == 0) {
            r.net.script.emplace_back(response(503, "busy"));
        } else {
            r.net.script.emplace_back(
                net::Error{.code = net::Code::connect, .message = "refused", .fix = {}});
        }
    }
}

std::chrono::milliseconds slept(const Rig& r) {
    return std::ranges::fold_left(r.clock.sleeps, std::chrono::milliseconds{0}, std::plus{});
}

} // namespace

TEST_CASE("hub: an outage of hours is a pause, said once", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    down(r, 200); // five quick tries a round, forty rounds
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(slept(r) > std::chrono::hours{2});
    CHECK(slept(r) < std::chrono::hours{5});
    CHECK(r.seen.events() == std::vector<std::string>{"wait openrouter 503", "over openrouter 1"});
}

TEST_CASE("hub: an Esc during an outage ends the call as cancelled, and the wait with it",
          "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    down(r, 200);
    r.clock.cancel_from = 6; // past the quick tries: inside the wait
    const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().kind == provider::ErrorKind::cancelled);
    CHECK(r.seen.events() == std::vector<std::string>{"wait openrouter 503", "over openrouter 0"});
}

TEST_CASE("hub: an Esc between two cut replies ends the call as cancelled", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    r.net.script.emplace_back(cut_reply());
    r.clock.cancel_from = 0;
    const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().kind == provider::ErrorKind::cancelled);
}

TEST_CASE("hub: a provider that never replied is not waited for", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    down(r, 5);
    const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().message.contains("no reply yet from openrouter.ai"));
    CHECK(slept(r) == std::chrono::seconds{15});
    CHECK(r.seen.events().empty());

    // Another provider's resumed run proves nothing about this one.
    down(r, 5);
    hub.wait_from_start("elsewhere");
    CHECK_FALSE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());

    // A resumed run of its own has seen it work.
    down(r, 10);
    hub.wait_from_start("openrouter");
    CHECK(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
}

TEST_CASE("hub: once the resumed run gives way, its provider must answer again first",
          "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    hub.wait_from_start("openrouter");
    hub.stop_waiting_from_start();
    down(r, 5);
    const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().message.contains("no reply yet from openrouter.ai"));
}

TEST_CASE("hub: what waiting cannot cure comes back at once, in the middle of a run too",
          "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    const std::vector<std::pair<unsigned, std::string>> final_answers{
        {400, "bad"},
        {401, "key revoked"},
        {402, "no credit"},
        {404, "no such model"},
        {429, R"({"error":{"code":"insufficient_quota","message":"check your plan"}})"}};
    for (const auto& [code, body] : final_answers) {
        INFO(code);
        r.net.script.emplace_back(response(code, body));
        const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().status == static_cast<int>(code));
        r.net.script.clear();
    }
    CHECK(r.clock.sleeps.empty());
}

TEST_CASE("hub: a reply cut off is asked again, and said to be void", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    for (int i = 0; i < 5; ++i) {
        r.net.script.emplace_back(cut_reply());
    }
    provider::Request request;
    request.model = "openrouter/z-ai/glm-5.3";
    RecordingSink sink;
    const auto reply = run(hub.stream(request, sink));
    REQUIRE(reply.has_value());
    CHECK(text_of(*reply) == "Hello from lol."); // nothing of the cut ones
    CHECK(std::ranges::count(sink.lines, "restart") == 5);
    CHECK(r.seen.events().empty()); // it answers: no outage
}

TEST_CASE("hub: an upstream error in the middle of a reply is a cut, whatever had arrived",
          "[app][provider]") {
    // As OpenRouter sent it inside a 200, after the model had started.
    constexpr std::string_view kUpstream =
        R"(data: {"id":"gen-1","object":"chat.completion.chunk","choices":[],"error":{"code":502,)"
        R"("message":"Upstream error from X: Service temporarily unavailable. Please retry.",)"
        R"("metadata":{"error_type":"provider_unavailable"}}})"
        "\n\n";
    const std::vector<std::string> started{
        R"(data: {"choices":[{"index":0,"delta":{"reasoning":"Let me think"}}]})",
        R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"c1","type":"function",)"
        R"("function":{"name":"bash","arguments":"{\"command\":\"rm -"}}]}}]})",
        R"(data: {"choices":[{"index":0,"delta":{"content":"Hel"}}]})"};
    for (const auto& first : started) {
        INFO(first);
        Rig r;
        auto hub = r.hub(true); // --max-cost
        r.net.script.emplace_back(response(200, first + "\n\n" + std::string{kUpstream}));
        const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
        REQUIRE(reply.has_value());
        CHECK(text_of(*reply) == "Hello from lol.");
        CHECK(reply->parts.size() == 1); // no part of a tool call
        REQUIRE(r.usage.records.size() == 2);
        CHECK(r.usage.records[0].usage == provider::Usage{});
        CHECK_FALSE(r.usage.records[0].cost_usd.has_value());
        CHECK(r.usage.records[0].ceiling_usd.value_or(0) > 0);
        CHECK(r.usage.records[1].cost_usd.has_value());
    }
}

TEST_CASE("hub: a connection reset after the reply had started is a cut, not the end",
          "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    r.net.before_error =
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"reasoning\":\"Let me\"}}]}\n\n";
    r.net.script.emplace_back(net::Error{.code = net::Code::connect,
                                         .message = "reading response body: connection closed by "
                                                    "peer (Connection reset by peer)",
                                         .fix = {}});
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(text_of(*reply) == "Hello from lol.");
    CHECK(r.clock.sleeps == std::vector<std::chrono::milliseconds>{std::chrono::seconds{2}});
    CHECK(r.seen.events().empty()); // it answers: no outage
}

TEST_CASE("hub: a caller with another model to turn to is not made to wait", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    down(r, 5);
    provider::Request request;
    request.model = "openrouter/z-ai/glm-5.3";
    request.wait_out_outages = false;
    RecordingSink sink;
    const auto failed = run(hub.stream(request, sink));
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().status == 503);
    CHECK(slept(r) == std::chrono::seconds{15});
    CHECK(r.seen.events().empty());
}

TEST_CASE("hub: six cuts in a row end the call; an outage between two does not start it again",
          "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    for (int i = 0; i < 6; ++i) {
        r.net.script.emplace_back(cut_reply());
    }
    const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().message.contains("cut off 6 times in a row"));
    CHECK(failed.error().output_started); // whoever picked the model must not blame it
    CHECK(r.net.script.empty());

    // A network that drops long replies and fails connects would otherwise pay for ever.
    for (int round = 0; round < 3; ++round) {
        r.net.script.emplace_back(cut_reply());
        r.net.script.emplace_back(cut_reply());
        down(r, 5);
    }
    const auto mixed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(mixed.has_value());
    CHECK(mixed.error().message.contains("cut off 6 times in a row"));

    // A complete reply starts the count again.
    r.net.script.clear();
    for (int i = 0; i < 5; ++i) {
        r.net.script.emplace_back(cut_reply());
    }
    CHECK(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    for (int i = 0; i < 5; ++i) {
        r.net.script.emplace_back(cut_reply());
    }
    CHECK(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
}

TEST_CASE("hub: a command key that ran out is fetched again and the call goes on",
          "[app][provider]") {
    Rig r;
    r.key = "!token";
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    r.printed = "token-2";
    r.net.script.emplace_back(response(401, "expired"));
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(r.renewed == 1);
    CHECK(std::ranges::any_of(r.net.requests.back().headers,
                              [](const auto& h) { return h.value.contains("token-2"); }));

    // The command prints the same key again: it is refused for good.
    r.net.script.emplace_back(response(401, "revoked"));
    const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().status == 401);
    CHECK(r.renewed == 1);
}

TEST_CASE("outages: many agents make one line, and a new outage makes another", "[app]") {
    agent::test::RecordingObserver seen;
    app::Outages outages(&seen);
    const provider::SystemTime now{};
    {
        const app::Outages::Wait first(outages, "a", now, "503");
        const app::Outages::Wait second(outages, "a", now, "503");
        outages.answered("a");
        CHECK(first.over());
        const app::Outages::Wait again(outages, "a", now, "529");
        CHECK(second.over());
        CHECK_FALSE(again.over());
    }
    CHECK(seen.events() ==
          std::vector<std::string>{"wait a 503", "over a 1", "wait a 529", "over a 0"});
}

TEST_CASE("outages: the gaps grow to five minutes, a fifth up or down", "[app]") {
    CHECK(app::outage_gap(0, 0.5) == std::chrono::seconds{15});
    CHECK(app::outage_gap(0, 0) == std::chrono::seconds{12});
    CHECK(app::outage_gap(1000, 0.5) == std::chrono::minutes{5});
    CHECK(app::outage_gap(1000, 1) == std::chrono::minutes{6});
}

TEST_CASE("ledger: agents that park for the same reset say it once", "[app]") {
    std::vector<provider::SystemTime> parks;
    app::Ledger ledger{{}, {}, {}, [&](provider::SystemTime t) { parks.push_back(t); }};
    const provider::SystemTime reset{std::chrono::hours{1}};
    ledger.on_park(reset);
    ledger.on_park(reset + std::chrono::seconds{2});
    ledger.on_park(reset + std::chrono::hours{5});
    CHECK(parks.size() == 2);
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

TEST_CASE("ledger: a run on several models says what each cost, and an unknown cost as tokens",
          "[app]") {
    app::Ledger ledger{{}, {}, {}};
    ledger.on_usage({.model = "z-ai/glm-5.4", .usage = {.in = 10}, .cost_usd = 0.25});
    CHECK(ledger.by_model().empty()); // one model: the total says it
    ledger.on_usage({.model = "anthropic/claude-fable-5.2", .usage = {.in = 10}, .cost_usd = 2.5});
    ledger.on_usage({.model = "z-ai/glm-5.4", .usage = {.in = 10}, .cost_usd = 0.25});
    ledger.on_usage({.model = "new", .usage = {.in = 10}, .cost_usd = 0.1});
    ledger.on_usage({.model = "new", .usage = {.in = 10}, .cost_usd = {}});
    CHECK(ledger.by_model() == std::format("models: claude-fable-5.2 {} · glm-5.4 {} · new 20 tok",
                                           ui::show::money(2.5),
                                           ui::show::money(0.5)));
    ledger.begin_run();
    CHECK(ledger.by_model().empty());
    CHECK(ledger.totals().tokens == 50);
}

TEST_CASE("ledger: what is left of the cap goes by what the cap counts", "[app]") {
    app::Ledger ledger{1.0, {}, {}};
    CHECK(ledger.left_usd() == 1.0);
    ledger.on_usage({.usage = {.cache_read = 10}, .cost_usd = {}, .ceiling_usd = 0.75});
    CHECK(ledger.left_usd() == 0.25);
    CHECK_FALSE(app::Ledger{{}, {}, {}}.left_usd());
}

TEST_CASE("hub: a list that is too old answers at once, and its owner is told", "[app][provider]") {
    Rig rig;
    std::vector<std::string> told;
    app::ModelHub hub{
        {config::Provider{
            .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "not-a-key"}},
        rig.keys,
        app::HubDeps{.transport = rig.net,
                     .cache = rig.kv,
                     .clock = rig.clock,
                     .gauge = rig.gauge,
                     .catalog = rig.catalog,
                     .listener = nullptr,
                     .priced_only = false,
                     .on_stale = [&](const std::string& p) { told.push_back(p); }}};
    const auto lists = [&] {
        return std::ranges::count_if(rig.net.requests, [](const auto& r) {
            return r.url.contains("openrouter.ai") && r.url.contains("/models");
        });
    };
    // models.dev is down in this rig: an old copy stands in for it.
    rig.kv.put("models.dev:v3", "{}");
    rig.kv.put("models.dev:v3:fetched", R"({"at":1,"etag":""})");
    REQUIRE(run(hub.models("openrouter")).has_value());
    const auto asked = lists();
    told.clear();
    rig.clock.advance(provider::Catalog::kTtl);
    const auto old = run(hub.listing("openrouter"));
    REQUIRE(old.has_value());
    CHECK(old->stale);
    CHECK(old->models.size() == 3);
    CHECK(told == std::vector<std::string>{"openrouter"});
    CHECK(lists() == asked);

    REQUIRE(run(hub.refresh("openrouter")).has_value());
    CHECK(lists() == asked + 1);
    CHECK_FALSE(run(hub.refresh("nobody")).has_value());
}

TEST_CASE("list refresher: stop() cancels a list that never comes, and nothing starts after it",
          "[app][provider][concurrency]") {
    Rig rig;
    rig.net.hangs = true;
    auto hub = rig.hub(false);
    boost::asio::io_context io;
    auto work = boost::asio::make_work_guard(io);
    std::jthread thread([&] { io.run(); });
    {
        app::ListRefresher refresher(io.get_executor());
        const auto ask = [&hub] { return hub.refresh("openrouter"); };
        refresher.want("openrouter", ask);
        refresher.want("openrouter", ask); // under way: not asked twice
        const auto begun = std::chrono::steady_clock::now();
        refresher.stop();
        CHECK(std::chrono::steady_clock::now() - begun < std::chrono::seconds{20}); // not a minute
        refresher.want("openrouter", ask);
    }
    work.reset();
}
