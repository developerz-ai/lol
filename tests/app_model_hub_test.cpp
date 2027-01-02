// ModelHub against a router that speaks both formats (OpenRouter): which dialect each model gets,
// where prices come from, and that --max-cost still refuses what has none.

#include "lol/agent/history.hpp"
#include "lol/agent/loop.hpp"
#include "lol/app/list_refresher.hpp"
#include "lol/app/log.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/app/models.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/within.hpp"
#include "lol/config/keys.hpp"
#include "lol/config/refs.hpp"
#include "lol/config/scrub.hpp"
#include "lol/provider/probe.hpp"
#include "lol/ui/format.hpp"

#include "support/agent_fakes.hpp"
#include "support/provider_fakes.hpp"
#include "support/temp_dir.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <exception>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <semaphore>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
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
   "context_length":200000,"pricing":{"prompt":"0.000003","completion":"0.000015"},
   "top_provider":{"context_length":200000,"max_completion_tokens":64000}}],
  "total_count":3,"links":{"next":null}})json";

// The same address asked with an `anthropic-version` header: other ids, no prices.
constexpr std::string_view kAnthropicView = R"json({"data":[
  {"id":"anthropic/z-ai/glm-5.3[1m]","type":"model","display_name":"Z.ai: GLM 5.3",
   "created_at":"2026-08-18T18:57:35+00:00","max_input_tokens":1048576,"max_tokens":943718,
   "capabilities":null}],
  "has_more":false,"first_id":"anthropic/z-ai/glm-5.3[1m]",
  "last_id":"anthropic/z-ai/glm-5.3[1m]"})json";

constexpr std::string_view kBase = "https://openrouter.ai/api/v1";

// Nothing comes for `silence`. True when the call was cancelled meanwhile: net::HttpsClient says
// that with a value, kCancelled, and throws nothing.
boost::asio::awaitable<bool> cancelled_in(std::chrono::milliseconds silence) {
    boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor, silence);
    const auto awaited =
        co_await timer.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
    const auto& [ec] = awaited;
    co_return static_cast<bool>(ec);
}

net::Error cancelled_call() {
    return net::make_error(net::Code::cancelled, "request cancelled");
}

// Answers by path and headers, as the router does, instead of by a script.
class OpenRouter final : public provider::Transport {
public:
    std::vector<net::Request> requests;
    bool lists = true;
    std::string levels;        // GLM's, over `low`, as the list says them: `"high","max"`
    std::string expired;       // a key: all but model calls get a 401 with it (those: `script`)
    bool hangs = false;        // the list never comes
    std::string hangs_at;      // the same for one of several
    bool gateway = false;      // its models have a billing class: it has a pool status too
    bool pool_hangs = false;   // that status never comes
    std::string pool_hangs_at; // the same for one of several
    std::string pool = R"({"data":[{"id":"a","accounts":1,"available":1}]})";
    unsigned pool_status = 200;
    std::string credit = R"({"data":{"limit":50,"limit_remaining":41.7}})";
    std::function<void()> on_account; // runs once, while what an account says is under way
    std::function<void()> on_list;    // the same for a list of models
    std::chrono::milliseconds slow{0};
    std::deque<std::variant<net::Response, net::Error>> script; // replies before the good one
    std::string before_error; // what arrives before an error of the script
    std::size_t silent = 0;   // so many replies are keep-alives and nothing else, by `clock`
    FakeClock* clock = nullptr;
    // Before the script: what a request gets for what it holds; nullopt = as any other.
    std::function<std::optional<net::Response>(const net::Request&)> by_request;
    std::function<bool(const net::Request&)> hangs_on; // it never comes, until an Esc
    std::function<void()> on_stream; // runs once, while the next reply is under way

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) override {
        const bool anthropic = has(request, "anthropic-version");
        const std::string url = request.url;
        const bool refused =
            !expired.empty() && std::ranges::any_of(request.headers, [&](const auto& h) {
                return h.value.contains(expired);
            });
        requests.push_back(std::move(request));
        if (refused) {
            co_return response(401, "expired");
        }
        if (url.contains("models.dev")) {
            co_return response(503, "down"); // every price below is the router's own
        }
        if (url.ends_with("/key")) {
            co_return said_now(200, credit);
        }
        if (url.contains("/providers")) {
            if (pool_hangs || (!pool_hangs_at.empty() && url.starts_with(pool_hangs_at))) {
                if (co_await cancelled_in(std::chrono::minutes{1})) {
                    co_return std::unexpected(cancelled_call());
                }
            }
            co_return said_now(pool_status, pool);
        }
        if (url.contains("/models")) {
            if (auto hook = std::exchange(on_list, nullptr)) {
                hook();
            }
            if (hangs || (!hangs_at.empty() && url.starts_with(hangs_at))) {
                if (co_await cancelled_in(std::chrono::minutes{1})) {
                    co_return std::unexpected(cancelled_call());
                }
            }
            if (slow.count() > 0 && co_await cancelled_in(slow)) {
                co_return std::unexpected(cancelled_call());
            }
            std::string list{anthropic ? kAnthropicView : kList};
            const std::string_view id = R"("id":"z-ai/glm-5.3",)";
            if (const auto at = list.find(id); gateway && at != std::string::npos) {
                list.insert(at + id.size(), R"("billing_class":"subscription",)");
            }
            if (const auto at = list.find(id); !levels.empty() && at != std::string::npos) {
                list.insert(
                    at + id.size(),
                    std::format(R"("reasoning":{{"supported_efforts":["low",{}]}},)", levels));
            }
            co_return lists ? response(200, std::move(list)) : response(503, "busy");
        }
        co_return response(200, R"({"type":"message","content":[{"type":"text","text":"h"}]})");
    }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request request, net::OnChunk on_chunk) override {
        const bool anthropic = has(request, "anthropic-version");
        auto said = by_request ? by_request(request) : std::nullopt;
        const bool stuck = hangs_on && hangs_on(request);
        requests.push_back(std::move(request));
        if (auto hook = std::exchange(on_stream, nullptr)) {
            hook();
        }
        if (stuck) {
            (void)co_await cancelled_in(std::chrono::minutes{1});
            co_return std::unexpected(cancelled_call());
        }
        if (said) {
            co_return std::move(*said);
        }
        if (silent > 0) {
            --silent;
            (void)on_chunk(before_error);
            (void)hold_the_line(*clock, on_chunk);
            co_return response(200, "", {{"content-type", "text/event-stream"}});
        }
        auto reply = fixture(anthropic ? "anthropic/text.sse" : "openrouter/text.sse");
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

    // What `body` is now: on_account comes too late to change this answer.
    net::Response said_now(unsigned status, std::string body) {
        if (auto hook = std::exchange(on_account, nullptr)) {
            hook();
        }
        return response(status, std::move(body));
    }

    // How often it was asked what is left.
    [[nodiscard]] std::ptrdiff_t accounts_asked() const {
        return std::ranges::count_if(requests, [](const net::Request& q) {
            return q.url.ends_with("/key") || q.url.ends_with("/providers");
        });
    }

    static bool has(const net::Request& request, std::string_view header) {
        return std::ranges::any_of(request.headers,
                                   [&](const auto& h) { return h.name == header; });
    }
};

struct Usage final : provider::RouterListener {
    std::vector<provider::UsageRecord> records;

    void on_usage(const provider::UsageRecord& record) override { records.push_back(record); }

    void on_park(const provider::Park& /*park*/) override {}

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
    std::string base{kBase};
    std::string key = "not-a-key";
    std::string sort;
    std::string printed = "token-1"; // by a `!command` key
    int renewed = 0;
    std::chrono::milliseconds list_wait = std::chrono::minutes{1}; // a wait by accident shows
    std::function<void(const std::string&)> on_stale;
    config::KeyResolver keys{
        [](std::string_view) -> std::optional<std::string> { return {}; },
        [this](std::string_view) -> std::expected<std::string, config::Error> { return printed; }};

    app::ModelHub hub(bool priced_only) {
        return app::ModelHub{
            {config::Provider{
                .name = "openrouter", .profile = "", .url = base, .key = key, .sort = sort}},
            keys,
            app::HubDeps{.transport = net,
                         .cache = kv,
                         .clock = clock,
                         .gauge = gauge,
                         .catalog = catalog,
                         .listener = &usage,
                         .priced_only = priced_only,
                         .observer = &seen,
                         .on_new_key = [this] { ++renewed; },
                         .on_stale = on_stale,
                         .roll = [] { return 0.0; },
                         .list_wait = list_wait}};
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

TEST_CASE("hub: a gateway's pool status holds up no list and no request, its owner reads it later",
          "[app][provider]") {
    // Failure first: the first request of every run waited up to 2 s for a line of the status bar.
    Rig r;
    r.base = "https://router.example.com/v1";
    r.net.gateway = true;
    r.net.pool_hangs = true; // for a minute: a wait for it would show
    std::vector<std::string> told;
    r.on_stale = [&](const std::string& provider) { told.push_back(provider); };
    auto hub = r.hub(false);
    const auto asked_pool = [&r] {
        return std::ranges::count_if(
            r.net.requests, [](const net::Request& q) { return q.url.contains("/providers"); });
    };
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(asked_pool() == 0);
    CHECK_FALSE(r.gauge.reading("openrouter").has_value());
    CHECK_FALSE(told.empty());
    told.clear();

    r.net.pool_hangs = false;
    // What its owner does in the background; models.dev is down here, the pool is read all the
    // same.
    std::ignore = run(hub.refresh("openrouter"));
    CHECK(asked_pool() == 1);
    CHECK(must(r.gauge.reading("openrouter")).label == "pool 1/1 ready");
    REQUIRE(run(hub.models("openrouter")).has_value());
    std::ignore = run(hub.refresh("openrouter"));
    CHECK(asked_pool() == 1); // just read; an outage reads it again
    CHECK(told.empty());

    // It changes as it is spent: a reply minutes later has it read again.
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(told.empty());
    r.clock.advance(std::chrono::minutes{5});
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK_FALSE(told.empty());
    CHECK(asked_pool() == 1); // by its owner, never on the way of a request
    std::ignore = run(hub.refresh("openrouter"));
    CHECK(asked_pool() == 2);
}

TEST_CASE("hub: a screen gets how the accounts stand the first time it asks", "[app][provider]") {
    // Failure first: /model listed a provider nobody had used yet, its account was asked in the
    // background, and the screen was drawn without it.
    using namespace boost::asio::experimental::awaitable_operators;
    Rig r;
    r.base = "https://router.example.com/v1";
    r.net.gateway = true;
    auto hub = r.hub(false);
    const auto asked_pool = [&r] {
        return std::ranges::count_if(
            r.net.requests, [](const net::Request& q) { return q.url.contains("/providers"); });
    };
    CHECK_FALSE(run(hub.account("openrouter"))); // not listed: nobody knows yet that it tells
    CHECK_FALSE(run(hub.account("nobody")));
    CHECK(asked_pool() == 0);
    REQUIRE(run(hub.models("openrouter")).has_value());

    // Two that want it at once ask once: the owner's refresh is under way beside the screen.
    const auto [mine, theirs, refreshed] =
        run(hub.account("openrouter") && hub.account("openrouter") && hub.refresh("openrouter"));
    CHECK(mine);
    CHECK(theirs);
    CHECK(asked_pool() == 1);
    CHECK(run(hub.account("openrouter")));
    CHECK(asked_pool() == 1); // just read
    r.clock.advance(std::chrono::minutes{5});
    CHECK(run(hub.account("openrouter")));
    CHECK(asked_pool() == 2);
}

TEST_CASE("hub: a screen that gave up on a slow account leaves it to the refresh",
          "[app][provider]") {
    using namespace boost::asio::experimental::awaitable_operators;
    Rig r;
    r.base = "https://router.example.com/v1";
    r.net.gateway = true;
    r.net.pool_hangs = true;
    auto hub = r.hub(false);
    REQUIRE(run(hub.models("openrouter")).has_value());
    const auto gives_up =
        [](app::ModelHub& asked,
           bool& hangs) -> boost::asio::awaitable<std::expected<bool, std::string>> {
        auto known =
            co_await app::within(std::chrono::milliseconds{20}, asked.account("openrouter"));
        hangs = false; // from here on it answers
        co_return known;
    };
    const auto [known, refreshed] =
        run(gives_up(hub, r.net.pool_hangs) && hub.refresh("openrouter"));
    CHECK_FALSE(known.value_or(false)); // the call was cancelled: it knows nothing yet
    CHECK(must(r.gauge.reading("openrouter")).label == "pool 1/1 ready");
    CHECK(run(hub.account("openrouter")));
}

TEST_CASE("hub: an account that has nothing to tell is not asked at every screen",
          "[app][provider]") {
    // Failure first: each /model asked again, and waited for it.
    const auto asks = [](Rig& r) {
        auto hub = r.hub(false);
        REQUIRE(run(hub.models("openrouter")).has_value());
        for (int i = 0; i < 3; ++i) {
            CHECK_FALSE(run(hub.account("openrouter")));
        }
        CHECK(r.net.accounts_asked() == 1);
        r.clock.advance(std::chrono::minutes{5});
        CHECK_FALSE(run(hub.account("openrouter")));
        CHECK(r.net.accounts_asked() == 2);
    };
    Rig uncapped;
    uncapped.net.credit = R"({"data":{"limit":null,"limit_remaining":null}})";
    asks(uncapped);
    for (const unsigned status : {404U, 503U}) {
        Rig r;
        r.base = "https://router.example.com/v1";
        r.net.gateway = true;
        r.net.pool_status = status;
        asks(r);
    }
}

namespace {

config::Provider keyed(std::string name, std::string url, std::string key) {
    return {.name = std::move(name), .profile = "", .url = std::move(url), .key = std::move(key)};
}

} // namespace

TEST_CASE("hub: what the old key's account said goes with the key", "[app][provider]") {
    // Failure first: "$41.70 of $50 left" stayed over a new key without a cap until lol ended.
    Rig r;
    std::vector<std::string> told;
    r.on_stale = [&](const std::string& provider) { told.push_back(provider); };
    auto hub = r.hub(false);
    REQUIRE(run(hub.models("openrouter")).has_value());
    REQUIRE(run(hub.account("openrouter")));
    r.gauge.mark_exhausted("openrouter", "z-ai/glm-5.3", r.clock.now() + std::chrono::hours{24});

    // Another provider comes: this one is as it was.
    const auto other = keyed("other", "https://llm.example.com/v1", "not-a-key");
    hub.reconfigure({keyed("openrouter", r.base, r.key), other}, {});
    CHECK(must(r.gauge.reading("openrouter")).label == "$41.70 of $50 left");
    CHECK(r.gauge.exhausted_until("openrouter", "z-ai/glm-5.3", r.clock.now()).has_value());
    CHECK(run(hub.account("openrouter")));
    CHECK(r.net.accounts_asked() == 1);

    r.net.credit = R"({"data":{"limit":null,"limit_remaining":null}})";
    hub.reconfigure({keyed("openrouter", r.base, "another-key"), other}, {});
    CHECK_FALSE(r.gauge.reading("openrouter").has_value());
    // Nor is the new key out of quota because the old one was.
    CHECK_FALSE(r.gauge.exhausted_until("openrouter", "z-ai/glm-5.3", r.clock.now()).has_value());
    // Its owner reads it after the next reply, with no list in between.
    told.clear();
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(told == std::vector<std::string>{"openrouter"});
    REQUIRE(run(hub.models("openrouter")).has_value());
    CHECK_FALSE(run(hub.account("openrouter")));
    CHECK(r.net.accounts_asked() == 2); // at once, not when the old answer is 5 minutes old

    // At another address there may be no such account: a list says so first.
    r.net.credit = R"({"data":{"limit":9,"limit_remaining":9}})";
    hub.reconfigure({keyed("openrouter", "https://llm.example.com/v1", "another-key"), other}, {});
    CHECK_FALSE(run(hub.account("openrouter")));
    CHECK(r.net.accounts_asked() == 2);
}

TEST_CASE("hub: a provider that went and came back is asked again", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(run(hub.models("openrouter")).has_value());
    REQUIRE(run(hub.account("openrouter")));
    hub.reconfigure({}, {});
    CHECK_FALSE(r.gauge.reading("openrouter").has_value());
    CHECK_FALSE(run(hub.account("openrouter")));
    hub.reconfigure({keyed("openrouter", r.base, r.key)}, {});
    REQUIRE(run(hub.models("openrouter")).has_value());
    CHECK(run(hub.account("openrouter")));
    CHECK(r.net.accounts_asked() == 2);
}

TEST_CASE("hub: an account read while the config changes is the new key's", "[app][provider]") {
    // Failure first: the old key's sources were stored after the reload, as just read.
    using namespace boost::asio::experimental::awaitable_operators;
    Rig r;
    r.base = "https://router.example.com/v1";
    r.net.gateway = true;
    r.net.pool = R"({"data":[{"id":"zai","accounts":3,"available":3}]})";
    auto hub = r.hub(false);
    REQUIRE(run(hub.models("openrouter")).has_value());
    r.net.on_account = [&] {
        r.net.pool = R"({"data":[{"id":"kimi","accounts":2,"available":1}]})";
        hub.reconfigure({keyed("openrouter", r.base, "another-key")}, {});
    };
    const auto [reader, waiter] = run(hub.account("openrouter") && hub.account("openrouter"));
    CHECK(reader);
    CHECK(waiter);
    CHECK(must(r.gauge.reading("openrouter")).label == "pool 1/2 ready");
    CHECK(r.net.accounts_asked() == 2);
    CHECK(run(hub.account("openrouter")));
    CHECK(r.net.accounts_asked() == 2); // just read

    // It is gone meanwhile: nothing is kept of it.
    r.clock.advance(std::chrono::minutes{5});
    r.net.on_account = [&] { hub.reconfigure({}, {}); };
    CHECK_FALSE(run(hub.account("openrouter")));
    CHECK_FALSE(r.gauge.reading("openrouter").has_value());
}

TEST_CASE("models: one slow router holds no screen, and the others' accounts are there",
          "[app][provider][concurrency]") {
    Rig r;
    r.net.gateway = true;
    r.net.pool_hangs_at = "https://slow.example.com";
    const auto entry = [](std::string profile, std::string url) {
        return config::Provider{.name = profile + ".router",
                                .profile = profile,
                                .url = std::move(url),
                                .key = "not-a-key"};
    };
    app::ModelHub hub{{entry("work", "https://slow.example.com/v1"),
                       entry("home", "https://router.example.com/v1"),
                       entry("lab", "https://router2.example.com/v1")},
                      r.keys,
                      app::HubDeps{.transport = r.net,
                                   .cache = r.kv,
                                   .clock = r.clock,
                                   .gauge = r.gauge,
                                   .catalog = r.catalog}};
    app::LiveScrubber scrubber;
    boost::asio::io_context io;
    boost::asio::thread_pool blocking{1};
    app::Models models{app::ModelsDeps{.hub = hub,
                                       .catalog = r.catalog,
                                       .scrubber = scrubber,
                                       .io = io,
                                       .blocking = blocking.get_executor(),
                                       .main_model = [] { return std::string{"home.router/x"}; },
                                       .accounts_wait = std::chrono::milliseconds{100}}};
    CHECK(models.profile_in_use() == "home");
    auto work = boost::asio::make_work_guard(io);
    std::jthread thread([&] { io.run(); });
    const auto listing = models.list();
    REQUIRE(listing.providers.size() == 3);
    CHECK_FALSE(r.gauge.reading("home.router").has_value());
    const auto start = std::chrono::steady_clock::now();
    models.read_accounts(listing);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds{20}); // it hangs for 60
    CHECK(r.gauge.reading("home.router").has_value());
    CHECK(r.gauge.reading("lab.router").has_value());
    CHECK_FALSE(r.gauge.reading("work.router").has_value());
    CHECK(models.read_account("home.router"));
    CHECK(models.read_account("nobody")); // it has no account to wait for
    CHECK_FALSE(models.read_account("work.router"));
    work.reset();
    blocking.join();
}

TEST_CASE("models: a provider whose list hangs holds up the others' for a moment, once",
          "[app][provider][concurrency]") {
    // Failure first: `/model glm` waited two minutes for a host that accepts and never answers,
    // and two more when the name matched nothing.
    Rig r;
    r.net.hangs_at = "https://slow.example.com";
    const auto entry = [](std::string name, std::string url) {
        return config::Provider{
            .name = std::move(name), .profile = "", .url = std::move(url), .key = "not-a-key"};
    };
    std::vector<std::string> later;
    app::ModelHub hub{{entry("slow", "https://slow.example.com/v1"),
                       entry("home", "https://router.example.com/v1")},
                      r.keys,
                      app::HubDeps{.transport = r.net,
                                   .cache = r.kv,
                                   .clock = r.clock,
                                   .gauge = r.gauge,
                                   .catalog = r.catalog,
                                   .on_stale = [&](const std::string& p) { later.push_back(p); },
                                   .list_wait = std::chrono::milliseconds{100}}};
    app::LiveScrubber scrubber;
    scrubber.use({});
    boost::asio::io_context io;
    boost::asio::thread_pool blocking{1};
    app::Models models{app::ModelsDeps{.hub = hub,
                                       .catalog = r.catalog,
                                       .scrubber = scrubber,
                                       .io = io,
                                       .blocking = blocking.get_executor(),
                                       .main_model = [] { return std::string{"home/x"}; }}};
    auto work = boost::asio::make_work_guard(io);
    std::jthread thread([&] { io.run(); });
    const std::vector<std::string> wanted{"no such model"};
    const auto start = std::chrono::steady_clock::now();
    const auto listing = models.list({}, wanted);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds{20}); // it hangs for 60
    work.reset();
    thread.join();
    blocking.join();
    REQUIRE(listing.providers.size() == 1);
    CHECK(listing.providers[0].name == "home");
    REQUIRE(listing.failed.size() == 1);
    CHECK(listing.failed[0].line == "slow: no model list within 0.1 s");
    CHECK(std::ranges::count(later, "slow") == 1); // it comes in the background
    CHECK(std::ranges::count_if(r.net.requests, [](const net::Request& q) {
              return q.url.starts_with("https://slow.example.com");
          }) == 1);
}

TEST_CASE("hub: OpenRouter is asked what is left of the key's credit, and nobody else is",
          "[app][provider]") {
    for (const bool openrouter : {true, false}) {
        Rig r;
        if (!openrouter) {
            r.base = "https://llm.example.com/v1"; // no gateway either: it has nothing to say
        }
        std::vector<std::string> told;
        r.on_stale = [&](const std::string& provider) { told.push_back(provider); };
        auto hub = r.hub(false);
        REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
        CHECK(told.empty() != openrouter);
        std::ignore = run(hub.refresh("openrouter"));
        const auto account = std::ranges::count_if(r.net.requests, [](const net::Request& q) {
            return q.url.ends_with("/key") || q.url.ends_with("/providers");
        });
        CHECK(account == (openrouter ? 1 : 0));
        const auto left = r.gauge.reading("openrouter");
        REQUIRE(left.has_value() == openrouter);
        if (openrouter) {
            CHECK(r.net.requests.back().url == "https://openrouter.ai/api/v1/key");
            CHECK(must(left).label == "$41.70 of $50 left");
        }
    }
}

namespace {

// multi-ai-router: many vendors behind one address, one row per model, no word of its own on
// models.dev. Rows as routes/v1/models.ts writes them for a Bearer key.
constexpr std::string_view kGatewayRows = R"json({"object":"list","data":[
  {"id":"gpt-6.2-sol","object":"model","created":1765000000,"owned_by":"openai-oauth",
   "reasoning":{"supported":true,"effort":["low","medium","high"]},
   "billing_class":"subscription","billing_classes":["subscription"]},
  {"id":"glm-5.4","object":"model","created":1765000000,"owned_by":"zai",
   "billing_class":"metered","billing_classes":["metered"]},
  {"id":"glm-plan","object":"model","created":1765000000,"owned_by":"zai",
   "preferred_dialect":"anthropic","billing_class":"subscription"},
  {"id":"gpt-chat","object":"model","created":1765000000,"owned_by":"openai-oauth",
   "preferred_dialect":"openai-chat","billing_class":"subscription"},
  {"id":"sonnet","object":"model","created":1765000000,"owned_by":"anthropic-oauth",
   "resolved_model":"claude-sonnet-5-5","billing_class":"subscription"},
  {"id":"coder","object":"model","created":1765000000,"owned_by":"openai-compatible",
   "resolved_model":"deepseek-flash","billing_class":"metered"},
  {"id":"flash-x","object":"model","created":1765000000,"owned_by":"zai",
   "billing_class":"metered"},
  {"id":"house-model","object":"model","created":1765000000,"owned_by":"openai-compatible",
   "billing_class":"metered"}]})json";

struct Gateway final : provider::Transport {
    std::vector<net::Request> calls; // to a model
    std::vector<std::string> asked;  // every other path
    std::vector<net::Header> says;   // on each reply
    std::string anthropic = "router/sealed_tool_call.sse";

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) override {
        asked.push_back(request.url);
        const bool list = request.url.ends_with("/v1/models");
        co_return list ? response(200, std::string{kGatewayRows}) : response(503, "none");
    }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request request, net::OnChunk on_chunk) override {
        const bool messages = request.url.ends_with("/messages");
        calls.push_back(std::move(request));
        auto reply = fixture(messages ? std::string_view{anthropic} : "zai/tool_call.sse");
        (void)on_chunk(std::span<const char>(reply.body.data(), reply.body.size()));
        reply.body.clear();
        reply.headers.insert(reply.headers.end(), says.begin(), says.end());
        co_return reply;
    }
};

struct GatewayRig {
    Gateway net;
    MemoryKv kv;
    FakeClock clock;
    provider::FuelGauge gauge;
    provider::Catalog catalog{net, kv, clock};
    config::KeyResolver keys{
        [](std::string_view) -> std::optional<std::string> { return {}; },
        [](std::string_view) -> std::expected<std::string, config::Error> { return "k"; }};
    app::ModelHub hub{
        {config::Provider{
            .name = "mar", .profile = "", .url = "https://router.example.com", .key = "k"}},
        keys,
        app::HubDeps{.transport = net,
                     .cache = kv,
                     .clock = clock,
                     .gauge = gauge,
                     .catalog = catalog,
                     .roll = [] { return 0.0; }}};

    // One more step of a tool loop: the reply and its result join the history.
    void step(provider::Request& request) {
        RecordingSink sink;
        auto reply = run(hub.stream(request, sink));
        REQUIRE(reply.has_value());
        provider::Message results{.role = provider::Role::tool};
        for (const auto& part : reply->parts) {
            if (const auto* call = std::get_if<provider::ToolCall>(&part)) {
                results.parts.emplace_back(
                    provider::ToolResult{.call_id = call->id, .content = "ok"});
            }
        }
        request.messages.push_back(std::move(*reply));
        request.messages.push_back(std::move(results));
    }
};

provider::Request first_step(std::string model) {
    return {.model = std::move(model),
            .system = "You are lol.",
            .messages = {provider::Message{.parts = {provider::Text{"fix the bug"}}}},
            .tools = {provider::ToolDef{.name = "read", .schema = {{"type", "object"}}}},
            .agent = "main",
            .session_secret = "s3cret"};
}

} // namespace

TEST_CASE("hub: behind a router each model is asked in the format the router says",
          "[app][provider]") {
    struct Case {
        const char* model;
        const char* path;
        const char* why;
    };

    const auto c = GENERATE(
        Case{"gpt-6.2-sol", "/v1/messages", "an OpenAI account, before the router said formats"},
        Case{"glm-5.4", "/v1/chat/completions", "nothing said: by the name"},
        Case{"glm-plan", "/v1/messages", "its word beats the name"},
        Case{"gpt-chat", "/v1/chat/completions", "its word beats the account"},
        Case{"sonnet", "/v1/messages", "an alias, by what it stands for"},
        Case{"coder", "/v1/chat/completions", "an alias of another vendor's"});
    CAPTURE(c.model, c.why);
    GatewayRig r;
    auto request = first_step(std::string{"mar/"} + c.model);
    r.step(request);
    REQUIRE(r.net.calls.size() == 1);
    CHECK(r.net.calls[0].url == std::string{"https://router.example.com"} + c.path);
    CHECK(boost::json::parse(r.net.calls[0].body).at("model").as_string() == c.model);
    // It says how it bills, so it speaks both formats: no test message to find out.
    CHECK(
        std::ranges::none_of(r.net.asked, [](const auto& u) { return u.ends_with("/messages"); }));
}

TEST_CASE("hub: a GPT model on a router's OpenAI account keeps its sealed reasoning",
          "[app][provider]") {
    // The router seals each reasoning item to its account and takes it back in this format alone;
    // without it the vendor's cache ends at the last reply, at every step.
    GatewayRig r;
    auto request = first_step("mar/gpt-6.2-sol");
    for (int i = 0; i < 3; ++i) {
        r.step(request);
    }
    REQUIRE(r.net.calls.size() == 3);
    const auto sealed = [&](std::size_t call) {
        const auto body = boost::json::parse(r.net.calls[call].body);
        std::size_t n = 0;
        for (const auto& m : body.at("messages").as_array()) {
            for (const auto& block : m.at("content").as_array()) {
                n += block.at("type") == "redacted_thinking" &&
                     block.at("data") == "mrs1.c2VhbGVk.bWFj";
                n += block.at("type") == "thinking" &&
                     block.at("signature") == "mrs1.c2VhbGVkLTI.bWFjMg";
            }
        }
        return n;
    };
    CHECK(sealed(0) == 0);
    CHECK(sealed(1) == 2);
    CHECK(sealed(2) == 4);
    // As the catalog says it can reason, it is told how much: the router makes "low" of it.
    CHECK(boost::json::parse(r.net.calls[0].body).at("thinking").at("budget_tokens") == 2048);
}

TEST_CASE("hub: what an alias stands for decides its quirks", "[app][provider]") {
    struct Case {
        const char* model;
        const char* what;
    };

    const auto c = GENERATE(Case{"coder", "resolved_model says deepseek"},
                            Case{"flash-x", "no name says a vendor, but its seller is one"});
    CAPTURE(c.model, c.what);
    GatewayRig r;
    auto request = first_step(std::string{"mar/"} + c.model);
    r.step(request);
    auto& parts = request.messages.edit(1).parts; // each edit() is a new copy of the message
    parts.insert(parts.begin(), provider::Thinking{.text = "look first"});
    r.step(request);
    CHECK(r.net.calls[1].body.contains(R"("reasoning_content":"look first")"));
}

TEST_CASE("hub: the prompt size a price jumps at, where it is worth a compaction",
          "[app][provider]") {
    using provider::Pricing;
    const auto model = [](Pricing pricing, std::string billing = {}) {
        return provider::ModelInfo{
            .id = "m", .pricing = std::move(pricing), .billing = std::move(billing)};
    };
    // As models.dev lists them on 2026-12-23.
    const Pricing haiku{.in = 0.1, .out = 0.5, .steps = {{.from = 100'000, .in = 0.5, .out = 2.5}}};
    const Pricing gpt{.in = 2, .out = 10, .steps = {{.from = 272'000, .in = 4, .out = 15}}};
    const Pricing qwen{.in = 0.03,
                       .out = 0.13,
                       .steps = {{.from = 32'000, .in = 0.1, .out = 0.4},
                                 {.from = 256'000, .in = 0.2, .out = 0.8}}};
    const Pricing mild{.in = 0.4, .out = 2.4, .steps = {{.from = 256'000, .in = 0.5, .out = 3}}};
    CHECK(app::dear_from(model(haiku)) == 100'000);
    CHECK(app::dear_from(model(gpt)) == 272'000);
    CHECK(app::dear_from(model(qwen)) == 256'000); // at 32k there is no room to work in
    CHECK(app::dear_from(model(mild)) == 0);       // a quarter more is no reason to forget
    CHECK(app::dear_from(model(Pricing{.in = 1, .out = 2})) == 0);
    CHECK(app::dear_from(provider::ModelInfo{.id = "m"}) == 0);
    CHECK(app::dear_from(model(haiku, "subscription")) == 0); // no price per token
    CHECK(app::dear_from(model(haiku, "metered")) == 100'000);
}

TEST_CASE("hub: a name that says no vendor is learned from the reply, once", "[app][provider]") {
    GatewayRig r;
    auto request = first_step("mar/house-model");
    r.step(request);                              // nothing is known: the generic set
    auto& parts = request.messages.edit(1).parts; // each edit() is a new copy of the message
    parts.insert(parts.begin(), provider::Thinking{.text = "look first"});
    r.step(request);
    CHECK_FALSE(r.net.calls[1].body.contains("reasoning_content"));

    r.net.says = {{"x-router-served-model", "kimi-k3"}, {"x-router-provider", "kimi"}};
    r.step(request);
    r.net.says.clear();
    r.step(request);
    CHECK(r.net.calls[3].body.contains(R"("reasoning_content":"look first")"));

    // The next lol knows it from its first request on.
    GatewayRig next;
    next.kv.values = r.kv.values;
    auto again = first_step("mar/house-model");
    again.messages = request.messages;
    next.step(again);
    CHECK(next.net.calls[0].body.contains(R"("reasoning_content":"look first")"));

    // The alias is moved to a model that wants no reasoning back: known from its first reply on.
    next.net.says = {{"x-router-served-model", "gpt-6.2-sol"}};
    next.step(again);
    next.step(again);
    CHECK_FALSE(next.net.calls[2].body.contains("reasoning_content"));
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

TEST_CASE("hub: OpenRouter is asked for the cheapest host, or the one the config says",
          "[app][provider]") {
    // `provider` of the last request that went out.
    const auto routing = [](const Rig& r) {
        const auto body = boost::json::parse(r.net.requests.back().body).as_object();
        const auto* provider = body.if_contains("provider");
        return provider == nullptr ? std::string{} : boost::json::serialize(*provider);
    };
    constexpr auto kModel = "openrouter/z-ai/glm-5.3";
    const auto asked = [&](std::string sort, std::string base, std::string model) {
        Rig r;
        r.sort = std::move(sort);
        r.base = std::move(base);
        auto hub = r.hub(false);
        const auto reply = ask(hub, std::move(model));
        REQUIRE(reply.has_value());
        return routing(r);
    };
    const std::string base{kBase};
    CHECK(asked("", "https://router.example.com/v1", kModel).empty()); // its own order stands
    CHECK(asked("balanced", base, kModel) == R"({"require_parameters":true})");
    CHECK(asked("", base, kModel) == R"({"sort":"price","require_parameters":true})");
    CHECK(asked("latency", base, kModel) == R"({"sort":"latency","require_parameters":true})");
    CHECK(asked("", "https://eu.openrouter.ai/api/v1", kModel) ==
          R"({"sort":"price","require_parameters":true})");
    CHECK(asked("latency", base, std::string{kModel} + ":nitro") ==
          R"({"require_parameters":true})"); // the id says it
}

TEST_CASE("hub: a changed sort reaches the next request", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(r.net.requests.back().body.contains(R"("sort":"price")"));
    hub.reconfigure({config::Provider{.name = "openrouter",
                                      .profile = "",
                                      .url = r.base,
                                      .key = r.key,
                                      .sort = "throughput"}},
                    {});
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(r.net.requests.back().body.contains(R"("sort":"throughput")"));
}

TEST_CASE("hub: a model on its fastest host keeps its price, window, level and fallbacks",
          "[app][provider][failover]") {
    Rig r;
    auto hub = r.hub(true); // --max-cost: without a price it would be refused
    constexpr auto kFastest = "openrouter/z-ai/glm-5.3:nitro";
    REQUIRE(ask(hub, kFastest).has_value());
    CHECK(r.net.requests.back().body.contains(R"("model":"z-ai/glm-5.3:nitro")"));
    CHECK(hub.known_limits(kFastest).window == 1'048'576);
    CHECK(hub.thinks({.provider = "openrouter", .model = "z-ai/glm-5.3:nitro"}) == true);
    REQUIRE(r.usage.records.size() == 1);
    CHECK(r.usage.records[0].model == "z-ai/glm-5.3:nitro");
    CHECK(r.usage.records[0].cost_usd.has_value());

    // What stands in for the model does so on any host, until the ending has a list of its own.
    REQUIRE(hub.set_fallbacks("openrouter/z-ai/glm-5.3", {"openrouter/anthropic/claude-test"})
                .has_value());
    CHECK(hub.chain(kFastest) ==
          std::vector<std::string>{kFastest, "openrouter/anthropic/claude-test"});
    REQUIRE(hub.set_fallbacks(kFastest, {"openrouter/z-ai/glm-5.3:free"}).has_value());
    CHECK(hub.chain(kFastest).back() == "openrouter/z-ai/glm-5.3:free");
    CHECK(hub.chain("openrouter/z-ai/glm-5.3").back() == "openrouter/anthropic/claude-test");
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

TEST_CASE("hub: a list that failed at the start is looked at again, and no call waits for it",
          "[app][provider]") {
    // Failure first: a list that was down for the first minute left a run of days without a
    // price and a window.
    Rig r;
    std::vector<std::string> told;
    r.on_stale = [&](const std::string& p) { told.push_back(p); };
    r.kv.put(provider::probe_cache_key("openrouter", kBase),
             R"({"anthropic":true,"openai_chat":true,"openai_responses":false})");
    r.net.lists = false;
    auto hub = r.hub(false);
    CHECK(run(hub.limits("openrouter/z-ai/glm-5.3")).window == 0);
    r.net.lists = true;
    CHECK(run(hub.limits("openrouter/z-ai/glm-5.3")).window == 0);
    CHECK(told.empty()); // not at every step

    r.clock.advance(std::chrono::minutes{5});
    const auto asked = r.net.requests.size();
    CHECK(run(hub.limits("openrouter/z-ai/glm-5.3")).window == 0);
    CHECK(r.net.requests.size() == asked);
    CHECK(told == std::vector<std::string>{"openrouter"});
    // models.dev is down in this rig: an old copy stands in for it.
    r.kv.put("models.dev:v5", "{}");
    r.kv.put("models.dev:v5:fetched", R"({"at":1,"etag":""})");
    REQUIRE(run(hub.refresh("openrouter")).has_value());
    CHECK(run(hub.limits("openrouter/z-ai/glm-5.3")).window == 1048576);
}

TEST_CASE("hub: an Esc while a list is read leaves the list to the next call", "[app][provider]") {
    // Failure first: the call it ended counted as an answer without a list, so the run went on
    // without a price and a window.
    Rig r;
    std::vector<std::string> told;
    r.on_stale = [&](const std::string& p) { told.push_back(p); };
    r.kv.put(provider::probe_cache_key("openrouter", kBase),
             R"({"anthropic":true,"openai_chat":true,"openai_responses":false})");
    r.net.hangs = true;
    auto hub = r.hub(false);
    const auto cut = run(
        app::within(std::chrono::milliseconds{20}, hub.limits("openrouter/z-ai/glm-5.3"))); // Esc
    CHECK_FALSE(cut.has_value());
    CHECK(told.empty()); // nobody was kept waiting too long
    r.net.hangs = false;
    CHECK(run(hub.limits("openrouter/z-ai/glm-5.3")).window == 1048576);
}

TEST_CASE("hub: a list that never comes does not fail the turn", "[app][provider]") {
    // Proves: a turn asks for the list, gives it up after the hub's list wait, and goes on with
    // the cost unknown.
    Rig r;
    r.list_wait = std::chrono::milliseconds{50};
    r.kv.put(provider::probe_cache_key("openrouter", kBase),
             R"({"anthropic":true,"openai_chat":true,"openai_responses":false})");
    r.net.hangs = true;
    auto hub = r.hub(false);
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    // Between the wait given here and the product's 5 s: it is this one that ended.
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds{4});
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

std::chrono::milliseconds slept(const auto& rig) {
    return std::ranges::fold_left(rig.clock.sleeps, std::chrono::milliseconds{0}, std::plus{});
}

// A gateway whose accounts all cool down, which says so in the body alone.
net::Response cooling(std::string_view seconds) {
    return response(503,
                    std::format(R"({{"error":{{"type":"overloaded_error","message":"cooling down",)"
                                R"("router":{{"retryable":true,"retry_after_s":{}}}}}}})",
                                seconds));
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

namespace {

// What the user had been told of an outage when each piece of a reply came.
struct ToldBySink final : provider::EventSink {
    const agent::test::RecordingObserver& seen;
    std::vector<std::vector<std::string>> at_output;

    explicit ToldBySink(const agent::test::RecordingObserver& s) : seen(s) {}

    void on_event(const provider::StreamEvent& event) override {
        if (provider::is_output(event)) {
            at_output.push_back(seen.events());
        }
    }
};

} // namespace

TEST_CASE("hub: the wait is over as the reply begins, not once it is whole", "[app][provider]") {
    // Failure first: `waiting for openrouter` stood there while the answer streamed, and
    // `openrouter answers again` came into the middle of its text.
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    down(r, 12);
    // A 200 is no answer yet: it begins with its usage, and then the server is overloaded.
    r.net.script.emplace_back(response(
        200,
        "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":9,\"completion_tokens\":0}}\n\n"
        "data: {\"error\":{\"code\":503,\"message\":\"overloaded\"}}\n\n"));
    down(r, 6);
    provider::Request request{.model = "openrouter/z-ai/glm-5.3", .max_tokens = 10};
    ToldBySink sink{r.seen};
    REQUIRE(run(hub.stream(request, sink)).has_value());
    CHECK(r.net.script.empty());
    const std::vector<std::string> told{"wait openrouter 503", "over openrouter 1"};
    REQUIRE_FALSE(sink.at_output.empty());
    CHECK(sink.at_output.front() == told);
    CHECK(r.seen.events() == told); // once
}

TEST_CASE("hub: a server that only holds the line open is waited for as any that is down",
          "[app][provider]") {
    // Failure first: 3.8 hours of asking (6.8 where the reply may be long), and not a word of it.
    Rig r;
    r.net.clock = &r.clock;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value()); // known to work
    const auto began = r.clock.now();
    r.net.silent = 3; // 10 min, then 20, and 20 in the first round of the wait
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(r.clock.now() - began < std::chrono::minutes{55});
    CHECK(r.seen.notices == std::vector<std::string>{
                                "openrouter/z-ai/glm-5.3: nothing but keep-alives for 10 min, so "
                                "lol asks once more"});
    CHECK(r.seen.events() ==
          std::vector<std::string>{"wait openrouter nothing but keep-alives for 20 min",
                                   "over openrouter 1"});

    // One that falls silent in mid-reply is asked again like any cut reply, and that is told.
    r.net.before_error = "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Hi\"}}]}\n\n";
    r.net.silent = 1;
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(r.seen.notices.size() == 2);
}

TEST_CASE("failover: a server that only holds the line open is left alone for a while, and told so",
          "[app][provider][failover]") {
    Rig r;
    r.net.clock = &r.clock;
    auto hub = r.hub(false);
    REQUIRE(hub.set_fallbacks("openrouter/z-ai/glm-5.3", {"openrouter/anthropic/claude-test"})
                .has_value());
    r.net.silent = 1;
    const auto began = r.clock.now();
    for (int step = 0; step < 3; ++step) {
        const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
        REQUIRE(reply.has_value());
        CHECK(reply->model == "anthropic/claude-test");
    }
    // Once, and until when: the calls after it say nothing.
    const auto until = r.clock.now() + std::chrono::minutes{40};
    CHECK(r.seen.notices ==
          std::vector<std::string>{std::format(
              "▶ failover: openrouter/z-ai/glm-5.3 → openrouter/anthropic/claude-test (nothing but "
              "keep-alives for 10 min, not asked until {})",
              app::until_text(until, r.clock.now()))});
    CHECK(r.clock.now() - began < std::chrono::minutes{12});
}

TEST_CASE("hub: a server that says when it is back is not asked before, nor left alone for days",
          "[app][provider]") {
    using std::chrono::hours;
    using std::chrono::minutes;
    const auto [told, waited] = GENERATE(table<const char*, std::chrono::milliseconds>(
        {{"600", minutes{10}}, {"400000", std::chrono::milliseconds{hours{1}}}}));
    CAPTURE(told);
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value()); // known to work
    r.net.script.emplace_back(response(503, "maintenance", {{"retry-after", told}}));
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(slept(r) == waited);
    CHECK(r.seen.events() == std::vector<std::string>{"wait openrouter 503", "over openrouter 1"});
}

TEST_CASE("hub: a gateway is asked when it says, after an hour at the latest", "[app][provider]") {
    // Failure first: a pool that cools for five hours was five hours of sleep, and in a new run it
    // was taken for a typo in the URL.
    using std::chrono::seconds;
    const auto [told, waited] = GENERATE(table<const char*, seconds>(
        {{"240", seconds{240}}, {"18000", seconds{3600}}, {"9000000000000000", seconds{3600}}}));
    const bool worked_before = GENERATE(true, false);
    CAPTURE(told, worked_before);
    Rig r;
    auto hub = r.hub(false);
    if (worked_before) {
        REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    }
    r.net.script.emplace_back(cooling(told));
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(slept(r) == waited);
}

TEST_CASE(
    "hub: a host that says when to come back has answered, so it is waited for from the start",
    "[app][provider]") {
    // Failure first: the first call of a run ended after one request with "no reply yet from".
    // A minute is no matter for the quick tries; 30 seconds are, so all five are used up first.
    const auto [status, told, times] = GENERATE(
        table<unsigned, const char*, int>({{503U, "60", 1}, {503U, "30", 5}, {529U, "30", 5}}));
    CAPTURE(status, told);
    Rig r;
    auto hub = r.hub(false);
    for (int i = 0; i < times; ++i) {
        r.net.script.emplace_back(response(status, "busy", {{"retry-after", told}}));
    }
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(r.net.script.empty());
    CHECK(r.seen.events() ==
          std::vector<std::string>{std::format("wait openrouter {}", status), "over openrouter 1"});
}

namespace {

using Reply = std::expected<provider::Message, provider::Error>;

constexpr const char* kGlm = "openrouter/z-ai/glm-5.3";
constexpr std::string_view kPoison = "the text it breaks on";

// The tiny request that asks whether a provider answers at all, and nothing the agents sent.
bool is_tiny(const net::Request& request) {
    return request.body.contains(R"("max_tokens":16,)") ||
           request.body.contains(R"("max_tokens":16})");
}

std::ptrdiff_t tiny_ones(const std::vector<net::Request>& requests) {
    return std::ranges::count_if(requests, is_tiny);
}

// It works, and answers a request that holds kPoison with `status` each time.
auto breaks_on_poison(unsigned status) {
    return [status](const net::Request& request) -> std::optional<net::Response> {
        return request.body.contains(kPoison)
                   ? std::optional{response(status, R"({"error":{"message":"internal error"}})")}
                   : std::nullopt;
    };
}

provider::Request holding(std::string_view text, std::string model = kGlm) {
    provider::Request request;
    request.model = std::move(model);
    request.max_tokens = 1000;
    request.agent = "main";
    request.messages.push_back(provider::Message{.parts = {provider::Text{std::string{text}}}});
    return request;
}

Reply send(app::ModelHub& hub, const provider::Request& request) {
    RecordingSink sink;
    return run(hub.stream(request, sink));
}

// Time for several calls on one thread: it moves on to whoever is due first, once all sleep.
class SharedClock final : public provider::Clock {
public:
    [[nodiscard]] provider::SystemTime now() const override { return now_; }

    boost::asio::awaitable<bool> sleep_for(std::chrono::milliseconds duration) override {
        const auto due = due_.insert(now_ + duration);
        do { // whoever is awake goes first
            co_await boost::asio::post(co_await boost::asio::this_coro::executor,
                                       boost::asio::use_awaitable);
        } while (due != due_.begin());
        now_ = std::max(now_, *due);
        due_.erase(due);
        co_return ++sleeps_ < 1000; // a call that waits without end ends here
    }

private:
    provider::SystemTime now_ = FakeClock{}.now();
    std::multiset<provider::SystemTime> due_;
    int sleeps_ = 0;
};

} // namespace

namespace {

// A provider that is ill from now on: it refuses the long requests, which hold kPoison, for
// `long_`, and answers any other. In between, `down` for `outage`, it answers nobody.
auto ill_for(const FakeClock& clock,
             std::chrono::minutes long_,
             std::chrono::minutes down = std::chrono::hours{100},
             std::chrono::minutes outage = {}) {
    return [&clock, start = clock.now(), long_, down, outage](
               const net::Request& request) -> std::optional<net::Response> {
        const auto past = clock.now() - start;
        if (past >= down && past < down + outage) {
            return response(503, "maintenance");
        }
        return past < long_ && request.body.contains(kPoison) ? std::optional{response(500, "oops")}
                                                              : std::nullopt;
    };
}

// The last thing its agent can do for it.
provider::Request last_try(const FakeClock& clock) {
    auto request = holding(kPoison);
    request.ask_on = true;
    request.broken_since = clock.now();
    return request;
}

constexpr std::chrono::minutes kForEver = std::chrono::hours{1000};

} // namespace

TEST_CASE("hub: a request that the provider breaks on each time is not waited for without end",
          "[app][provider]") {
    // Failure first: a provider that worked for every other request was waited for, for ever.
    const auto status = GENERATE(500U, 502U, 504U, 520U);
    CAPTURE(status);
    Rig r;
    r.clock.cancel_from = 300; // where it did wait for ever, this ends it
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.usage.records.clear();
    r.net.requests.clear();
    r.net.by_request = breaks_on_poison(status);
    const auto reply = send(hub, holding(kPoison));
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().status == static_cast<int>(status));
    CHECK_FALSE(provider::is_retryable(reply.error()));
    CHECK(provider::can_fail_over(reply.error())); // another model may take it
    const auto said = provider::describe(reply.error());
    CHECK(said.contains(std::to_string(status)));
    CHECK(said.contains("internal error"));
    CHECK(said.contains("it answers other requests"));
    // Three rounds, one question, and one more round: the last word is the real request's.
    CHECK(slept(r) == std::chrono::seconds{(4 * 15) + 12 + 24}); // roll 0: each gap a fifth less
    CHECK(tiny_ones(r.net.requests) == 1);
    CHECK(r.net.requests.size() == 21);
    CHECK(r.seen.events() ==
          std::vector<std::string>{std::format("wait openrouter {}", status), "over openrouter 1"});
    REQUIRE(r.usage.records.size() == 1); // the question is billed, and counted
    CHECK(r.usage.records[0].agent == "main");
    CHECK(r.usage.records[0].cost_usd.has_value());
    // What it holds is no word of the user's, and no tool.
    const auto tiny = std::ranges::find_if(r.net.requests, is_tiny);
    REQUIRE(tiny != r.net.requests.end());
    CHECK_FALSE(tiny->body.contains("tools"));
}

TEST_CASE("hub: a provider that is down is asked every half hour whether it is, and waited for",
          "[app][provider]") {
    using std::chrono::hours;
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    r.net.by_request = [&r, start = r.clock.now()](const auto&) {
        return r.clock.now() - start < hours{3} ? std::optional{response(500, "oops")}
                                                : std::nullopt;
    };
    REQUIRE(send(hub, holding("hello")).has_value());
    CHECK(slept(r) >= hours{3});
    CHECK(slept(r) < hours{3} + std::chrono::minutes{6});
    CHECK(tiny_ones(r.net.requests) >= 5);
    CHECK(tiny_ones(r.net.requests) <= 6);
    CHECK(r.seen.events() == std::vector<std::string>{"wait openrouter 500", "over openrouter 1"});
}

TEST_CASE("hub: a question that got no answer is asked again, and the request is found out",
          "[app][provider]") {
    // Failure first: the tiny request met a limit, or the end of an outage, and the wait for a
    // request that the provider breaks on was without an end again.
    using std::chrono::minutes;
    const auto status = GENERATE(429U, 500U, 401U);
    CAPTURE(status);
    Rig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    r.net.by_request = [&, asked = 0](const net::Request& request) mutable {
        if (is_tiny(request) && ++asked == 1) {
            return std::optional{response(status, "not now")};
        }
        return breaks_on_poison(500)(request);
    };
    const auto reply = send(hub, holding(kPoison));
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().only_this);
    CHECK(tiny_ones(r.net.requests) == 2);
    CHECK(slept(r) >= minutes{30});
    CHECK(slept(r) <= minutes{38});
}

TEST_CASE("hub: a question whose agent is stopped is the next one's to ask", "[app][provider]") {
    Rig r;
    SharedClock clock;
    app::ModelHub hub{
        {config::Provider{.name = "openrouter", .profile = "", .url = r.base, .key = r.key}},
        r.keys,
        app::HubDeps{.transport = r.net,
                     .cache = r.kv,
                     .clock = clock,
                     .gauge = r.gauge,
                     .catalog = r.catalog,
                     .listener = &r.usage,
                     .observer = &r.seen,
                     .roll = [] { return 0.5; }}};
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    r.net.by_request = breaks_on_poison(500);
    boost::asio::io_context io;
    boost::asio::cancellation_signal stop;
    r.net.hangs_on = [&, first = true](const net::Request& request) mutable {
        if (!is_tiny(request) || !std::exchange(first, false)) {
            return false;
        }
        boost::asio::post(io, [&stop] { stop.emit(boost::asio::cancellation_type::terminal); });
        return true;
    };
    const auto call = [](app::ModelHub& h,
                         std::optional<Reply>& out) -> boost::asio::awaitable<void> {
        const auto request = holding(kPoison);
        RecordingSink sink;
        out = co_await h.stream(request, sink);
    };
    std::optional<Reply> stopped;
    std::optional<Reply> goes_on;
    boost::asio::co_spawn(io,
                          call(hub, stopped),
                          boost::asio::bind_cancellation_slot(stop.slot(), boost::asio::detached));
    boost::asio::co_spawn(io, call(hub, goes_on), boost::asio::detached);
    const auto start = clock.now();
    io.run();
    REQUIRE(goes_on.has_value());
    REQUIRE_FALSE(must(goes_on).has_value());
    CHECK(must(goes_on).error().only_this);
    CHECK(clock.now() - start < std::chrono::minutes{10}); // not half an hour later
    CHECK(tiny_ones(r.net.requests) == 2);
}

TEST_CASE("hub: a provider that is coming back is not asked about the request it stumbles on",
          "[app][provider]") {
    // Failure first: after ten minutes of outage the first 500 passed for the third round of them,
    // and main left out its newest tool output over a provider that was starting up.
    using std::chrono::minutes;
    Rig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    r.net.by_request = ill_for(r.clock, minutes{20 + 8}, minutes{0}, minutes{20});
    REQUIRE(send(hub, holding(kPoison)).has_value());
    CHECK(slept(r) >= minutes{28});
    CHECK(tiny_ones(r.net.requests) == 0);
    CHECK(r.seen.events() == std::vector<std::string>{"wait openrouter 503", "over openrouter 1"});
}

TEST_CASE("hub: a short outage costs no question", "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    for (int i = 0; i < 10; ++i) {
        r.net.script.emplace_back(response(500, "oops"));
    }
    r.net.requests.clear();
    REQUIRE(send(hub, holding("hello")).has_value());
    CHECK(tiny_ones(r.net.requests) == 0);
}

TEST_CASE("hub: what is no riddle is waited for without a question", "[app][provider]") {
    // By its own word it has no room or is back later, or nobody answered: a tiny request that gets
    // through says nothing of a long one.
    const std::vector<std::variant<net::Response, net::Error>> answers{
        response(503, "busy"),
        response(529, "overloaded"),
        response(429, "slow down"),
        response(500, "oops", {{"retry-after", "20"}}),
        response(502, R"({"error":{"message":"cooling","router":{"retryable":true}}})"),
        net::Error{.code = net::Code::connect, .message = "refused", .fix = {}}};
    for (std::size_t n = 0; n < answers.size(); ++n) {
        CAPTURE(n);
        Rig r;
        auto hub = r.hub(false);
        REQUIRE(ask(hub, kGlm).has_value());
        r.net.script.assign(60, answers[n]);
        r.net.requests.clear();
        REQUIRE(send(hub, holding("hello")).has_value());
        CHECK(tiny_ones(r.net.requests) == 0);
    }
}

TEST_CASE("hub: a request with nothing left to change is asked on for half an hour",
          "[app][provider]") {
    // Failure first: a provider that was ill for ten minutes, and gave its long requests alone a
    // 500, ended a run of days in three.
    using std::chrono::minutes;
    Rig r;
    r.clock.cancel_from = 500;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    const auto start = r.clock.now();
    const bool gets_well = GENERATE(true, false);
    CAPTURE(gets_well);
    r.net.by_request = ill_for(r.clock, gets_well ? minutes{12} : kForEver);
    const auto reply = send(hub, last_try(r.clock));
    const auto took = r.clock.now() - start;
    if (gets_well) {
        REQUIRE(reply.has_value());
        CHECK(took >= minutes{12});
        CHECK(took <= minutes{18});
    } else {
        REQUIRE_FALSE(reply.has_value());
        CHECK(reply.error().only_this);
        CHECK(took >= minutes{30});
        CHECK(took <= minutes{31});
    }
    CHECK(tiny_ones(r.net.requests) == 0); // it is known by now
    CHECK(r.seen.events().empty());        // no outage: it answers others, and the line says so
    REQUIRE(r.seen.notices.size() == 1);
    CHECK(r.seen.notices[0] ==
          std::format("⏸ openrouter answers other requests, but not this one (500): lol asks again "
                      "until {}, then the run ends",
                      ui::show::clock_hm(start + minutes{30})));
}

TEST_CASE("hub: an outage in between starts the half hour anew", "[app][provider]") {
    using std::chrono::minutes;
    Rig r;
    r.clock.cancel_from = 1000;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    const auto start = r.clock.now();
    // Ill, then down for two hours, then ill again for a while.
    r.net.by_request = ill_for(r.clock, minutes{5 + 120 + 15}, minutes{5}, minutes{120});
    const auto reply = send(hub, last_try(r.clock));
    REQUIRE(reply.has_value());
    CHECK(r.clock.now() - start >= minutes{140});
    CHECK(r.seen.events() == std::vector<std::string>{"wait openrouter 503", "over openrouter 1"});
}

TEST_CASE("hub: main outlasts a provider that is ill, and ends when it stays so",
          "[app][provider][agent]") {
    using std::chrono::minutes;
    const auto [ill, going_on] = GENERATE(
        table<minutes, bool>({{minutes{12}, true}, {minutes{25}, true}, {kForEver, false}}));
    CAPTURE(ill.count());
    Rig r;
    r.clock.cancel_from = 500;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    const auto start = r.clock.now();
    r.net.by_request = ill_for(r.clock, ill);
    agent::test::FakeTools tools;
    const lol::test::TempDir dir;
    const auto end = agent::test::run_async([&](auto ex) {
        return [](auto ex2, app::ModelHub& h, Rig& rig, auto& t, std::filesystem::path cwd)
                   -> boost::asio::awaitable<agent::TurnEnd> {
            agent::AgentSpec spec;
            spec.models = {kGlm};
            agent::Agent main(ex2,
                              std::move(spec),
                              agent::Services{.model = h,
                                              .tools = t,
                                              .observer = rig.seen,
                                              .cwd = cwd,
                                              .scratch_dir = cwd,
                                              .inbox = nullptr});
            co_return co_await main.run(std::string{kPoison});
        }(ex, hub, r, tools, dir.path());
    });
    const auto took = r.clock.now() - start;
    CHECK(tiny_ones(r.net.requests) == 1); // the first time; none while it asks on
    if (going_on) {
        CHECK(end.status == agent::TurnEnd::Status::end_turn);
        CHECK(took >= ill);
    } else {
        CHECK(end.status == agent::TurnEnd::Status::failed);
        CHECK(end.text.contains("it answers other requests, so this one alone fails"));
        CHECK(took >= minutes{30}); // from the first failure, not from the last step
        CHECK(took <= minutes{35});
    }
}

TEST_CASE("hub: agents that wait for the same provider ask it one question between them",
          "[app][provider]") {
    const bool down = GENERATE(true, false);
    CAPTURE(down);
    Rig r;
    SharedClock clock;
    app::ModelHub hub{
        {config::Provider{.name = "openrouter", .profile = "", .url = r.base, .key = r.key}},
        r.keys,
        app::HubDeps{.transport = r.net,
                     .cache = r.kv,
                     .clock = clock,
                     .gauge = r.gauge,
                     .catalog = r.catalog,
                     .listener = &r.usage,
                     .observer = &r.seen,
                     .roll = [] { return 0.5; }}};
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    r.net.by_request = [&](const net::Request& request) -> std::optional<net::Response> {
        const bool back = clock.now() - FakeClock{}.now() > std::chrono::hours{1};
        if (down ? !back : request.body.contains(kPoison)) {
            return response(500, "oops");
        }
        return std::nullopt;
    };
    boost::asio::io_context io;
    std::vector<std::optional<Reply>> replies(3);
    for (auto& reply : replies) {
        boost::asio::co_spawn(
            io,
            [](app::ModelHub& h, std::optional<Reply>& out) -> boost::asio::awaitable<void> {
                const auto request = holding(kPoison);
                RecordingSink sink;
                out = co_await h.stream(request, sink);
            }(hub, reply),
            boost::asio::detached);
    }
    io.run();
    for (const auto& reply : replies) {
        REQUIRE(reply.has_value());
        CHECK(must(reply).has_value() == down);
        if (!down) {
            CHECK(provider::describe(must(reply).error()).contains("it answers other requests"));
        }
    }
    CHECK(tiny_ones(r.net.requests) == (down ? 2 : 1)); // in that hour, one each half of it
}

TEST_CASE("hub: a request that breaks one of a chain goes on to what stands in, unasked",
          "[app][provider][failover]") {
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(hub.set_fallbacks(kGlm, {"openrouter/anthropic/claude-test"}).has_value());
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    const bool other_is_down = GENERATE(false, true);
    r.net.by_request = [&](const net::Request& request) -> std::optional<net::Response> {
        if (request.body.contains("claude-test")) {
            return other_is_down ? std::optional{response(503, "busy")} : std::nullopt;
        }
        return breaks_on_poison(500)(request);
    };
    if (other_is_down) {
        r.clock.cancel_from = 60; // it may be back: waited for, and no question settles that
        CHECK(send(hub, holding(kPoison)).error().kind == provider::ErrorKind::cancelled);
    } else {
        const auto reply = send(hub, holding(kPoison));
        REQUIRE(reply.has_value());
        CHECK(reply->model == "anthropic/claude-test");
    }
    CHECK(tiny_ones(r.net.requests) == 0);
}

namespace {

// The output limits of the model calls so far, in order; and forgets them.
std::vector<std::int64_t> asked_for(OpenRouter& net) {
    std::vector<std::int64_t> out;
    for (const auto& request : std::exchange(net.requests, {})) {
        if (request.method == net::Method::post) {
            const auto body = boost::json::parse(request.body);
            out.push_back(body.at("max_tokens").to_number<std::int64_t>());
        }
    }
    return out;
}

using Limits = std::vector<std::int64_t>;

constexpr const char* kAllLevels = R"("medium","high","xhigh","max")";

// How much the last model call asked for thinking.
std::string last_effort(const OpenRouter& net) {
    return std::string{
        boost::json::parse(net.requests.back().body).at("reasoning").at("effort").as_string()};
}

// A step of an agent's own work, as its loop sends it.
provider::Request step(std::string_view text = "go on") {
    auto request = holding(text);
    request.max_tokens = 32'000;
    request.long_reply = true;
    return request;
}

} // namespace

TEST_CASE("hub: a level above `high` may take a longer reply, as long as it fits the window",
          "[app][provider][reasoning]") {
    // Failure first: `max` thought in the same 32k as any other level, and was cut off.
    using provider::Reasoning;
    Rig r;
    r.net.levels = kAllLevels;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value()); // its list is read
    r.net.requests.clear();
    const auto [level, limit] =
        GENERATE(table<std::optional<Reasoning>, std::int64_t>({{std::nullopt, 32'000},
                                                                {Reasoning::off, 32'000},
                                                                {Reasoning::high, 32'000},
                                                                {Reasoning::xhigh, 128'000},
                                                                {Reasoning::max, 128'000}}));
    hub.set_effort(level);
    REQUIRE(send(hub, step()).has_value());
    CHECK(asked_for(r.net) == Limits{limit});
    if (limit == 32'000) {
        return;
    }
    // A summary, a pulse: nothing of an agent's own work.
    auto other = step();
    other.long_reply = false;
    REQUIRE(send(hub, other).has_value());
    // A window of 1M that fills: half of it fits, then no more than ever.
    REQUIRE(send(hub, step(std::string(2'700'000, 'x'))).has_value());
    REQUIRE(send(hub, step(std::string(2'900'000, 'x'))).has_value());
    CHECK(asked_for(r.net) == Limits{32'000, 64'000, 32'000});
    // The second model of the list has no output limit there, and is not said to think.
    auto unknown = step();
    unknown.model = "openrouter/z-ai/glm-5.3:free";
    REQUIRE(send(hub, unknown).has_value());
    CHECK(asked_for(r.net) == Limits{32'000});
}

TEST_CASE("hub: a longer reply goes by the level that is sent, not by the one the user chose",
          "[app][provider][reasoning]") {
    // Failure first: a model that was asked for `high` might write 128k, as `max` was chosen.
    using provider::Reasoning;

    struct Case {
        const char* levels; // of its list
        Reasoning chosen;
        const char* sent;
        std::int64_t limit;
    };

    const auto c = GENERATE(values<Case>({
        {"", Reasoning::max, "high", 32'000}, // it says that it thinks, and not how much
        {R"("high")", Reasoning::max, "high", 32'000},
        {R"("high","max")", Reasoning::xhigh, "high", 32'000},
        {R"("high","xhigh")", Reasoning::max, "xhigh", 128'000},
        {R"("high","max")", Reasoning::max, "max", 128'000},
    }));
    CAPTURE(c.levels, c.sent);
    Rig r;
    r.net.levels = c.levels;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    hub.set_effort(c.chosen);
    REQUIRE(send(hub, step()).has_value());
    CHECK(last_effort(r.net) == c.sent);
    CHECK(asked_for(r.net) == Limits{c.limit});
}

TEST_CASE("hub: a level that its provider refuses takes the longer reply with it",
          "[app][provider][reasoning]") {
    Rig r;
    r.net.levels = kAllLevels; // more than who answers takes
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    hub.set_effort(provider::Reasoning::max);
    r.net.script.emplace_back(response(
        400,
        R"({"error":{"message":"Unsupported value: 'max' is not supported with this model."}})"));
    REQUIRE(send(hub, step()).has_value());
    CHECK(last_effort(r.net) == "high");
    CHECK(asked_for(r.net) == Limits{128'000, 32'000});
    REQUIRE(send(hub, step()).has_value());
    CHECK(last_effort(r.net) == "high");
    CHECK(asked_for(r.net) == Limits{32'000});
}

TEST_CASE("hub: under --max-cost a reply is no longer than at any other level",
          "[app][provider][reasoning]") {
    Rig r;
    r.net.levels = kAllLevels;
    auto hub = r.hub(true);
    hub.set_effort(provider::Reasoning::max);
    REQUIRE(send(hub, step()).has_value());
    CHECK(asked_for(r.net).back() == 32'000);
}

TEST_CASE("hub: a provider that refuses a longer reply is asked for the usual one, from then on",
          "[app][provider][reasoning]") {
    Rig r;
    r.net.levels = kAllLevels;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    hub.set_effort(provider::Reasoning::xhigh);
    r.net.script.emplace_back(response(
        402,
        R"({"error":{"code":402,"message":"This request requires more credits, or fewer max_tokens. You requested up to 128000 tokens, but can only afford 40000."}})"));
    REQUIRE(send(hub, step()).has_value());
    CHECK(asked_for(r.net) == Limits{128'000, 32'000});
    REQUIRE(send(hub, step()).has_value());
    CHECK(asked_for(r.net) == Limits{32'000});
    CHECK(r.clock.sleeps.empty());
}

TEST_CASE("hub: a request refused for more than its length fails as it did",
          "[app][provider][reasoning]") {
    Rig r;
    r.net.levels = kAllLevels;
    auto hub = r.hub(false);
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    hub.set_effort(provider::Reasoning::max);
    r.net.script.emplace_back(response(402, "no credit"));
    r.net.script.emplace_back(response(402, "no credit"));
    const auto reply = send(hub, step());
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().status == 402);
    CHECK(asked_for(r.net) == Limits{128'000, 32'000});
    REQUIRE(send(hub, step()).has_value()); // topped up: nothing was learned from it
    CHECK(asked_for(r.net) == Limits{128'000});
}

TEST_CASE("hub: who stands in for a model is not asked for that model's longest reply",
          "[app][provider][failover][reasoning]") {
    Rig r;
    r.net.levels = kAllLevels;
    auto hub = r.hub(false);
    REQUIRE(hub.set_fallbacks(kGlm, {"openrouter/anthropic/claude-test"}).has_value());
    REQUIRE(ask(hub, kGlm).has_value());
    REQUIRE(ask(hub, "openrouter/anthropic/claude-test").has_value());
    r.net.requests.clear();
    hub.set_effort(provider::Reasoning::max);
    r.net.script.emplace_back(response(401, "expired"));
    REQUIRE(send(hub, step()).has_value());
    CHECK(asked_for(r.net) == Limits{128'000, 32'000});
}

TEST_CASE("hub: who stands in for a model is asked for no more than its own list allows",
          "[app][provider][failover]") {
    // Failure first: it was asked for what the first one can write, a 400 that ended the call.
    Rig r;
    auto hub = r.hub(false);
    REQUIRE(hub.set_fallbacks(kGlm, {"openrouter/anthropic/claude-test"}).has_value());
    REQUIRE(ask(hub, kGlm).has_value());
    r.net.requests.clear();
    r.net.script.emplace_back(response(401, "expired"));
    auto request = holding("go on");
    request.max_tokens = 100'000;
    REQUIRE(send(hub, request).has_value());
    CHECK(asked_for(r.net) == Limits{100'000, 64'000});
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

TEST_CASE("hub: a provider whose first answer is a limit is waited for", "[app][provider]") {
    // Failure first, for the 403 (a plan's five hours are spent): the run ended and blamed the URL.
    for (const auto& limit : {response(429, "temporarily rate-limited upstream"),
                              provider::testing::fixture("moonshot/403-window.http")}) {
        CAPTURE(limit.status);
        Rig r;
        auto hub = r.hub(false);
        for (int i = 0; i < 7; ++i) { // past the quick tries
            r.net.script.emplace_back(limit);
        }
        REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
        CHECK(slept(r) > std::chrono::seconds{15});
        CHECK(r.seen.events().front() == std::format("wait openrouter {}", limit.status));
    }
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

TEST_CASE("hub: a certificate this machine rules out ends the call at once, on a resume too",
          "[app][provider]") {
    // Failure first: a run whose provider had worked waited for ever over a wrong SSL_CERT_FILE.
    const bool resumed = GENERATE(false, true);
    CAPTURE(resumed);
    Rig r;
    auto hub = r.hub(false);
    if (resumed) {
        hub.wait_from_start("openrouter");
    } else {
        REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    }
    r.net.script.emplace_back(net::Error{.code = net::Code::trust,
                                         .message = "cannot load CA certificates from '/no.pem'",
                                         .fix = "correct SSL_CERT_FILE, or unset it"});
    const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(failed.has_value());
    CHECK(provider::describe(failed.error()) ==
          "openrouter/z-ai/glm-5.3: cannot load CA certificates from '/no.pem' (fix: correct "
          "SSL_CERT_FILE, or unset it)");
    CHECK(r.clock.sleeps.empty());
    CHECK(r.seen.events().empty());
}

TEST_CASE("hub: a key that cannot be read is told apart from a config that is wrong",
          "[app][provider]") {
    Rig r;
    r.key = "$NOT_SET";
    auto hub = r.hub(false);
    const auto failed = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().kind == provider::ErrorKind::unset);
    CHECK(provider::fails_for_good(failed.error()));
    CHECK(provider::describe(failed.error()).contains("key $NOT_SET is not set"));
    CHECK(r.net.requests.empty());
    CHECK(ask(hub, "nobody/z-ai/glm-5.3").error().kind == provider::ErrorKind::config);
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
        // The cut reply is billed too: an estimate of it is shown, the most it can be is capped.
        const auto& cut = r.usage.records[0];
        CHECK(cut.estimated);
        CHECK(must(cut.cost_usd) > 0);
        CHECK(must(cut.cost_usd) <= must(cut.ceiling_usd));
        CHECK_FALSE(r.usage.records[1].estimated);
        CHECK(r.usage.records[1].cost_usd.has_value());
    }
}

TEST_CASE("hub: what a key may send in a minute bounds this run, and is no model's window",
          "[app][provider]") {
    // Failure first: a 413's number was stored as the window for good, so a user who had moved to a
    // paid tier went on compacting at 12k; a 429's was not used at all, and the same request was
    // refused until the run ended.
    for (const auto& [name, limit] : {std::pair{"groq/413-request-too-large.http", 12'000},
                                      std::pair{"openai/429-request-too-large.http", 30'000}}) {
        CAPTURE(name);
        Rig r;
        auto hub = r.hub(false);
        constexpr auto kModel = "openrouter/z-ai/glm-5.3";
        const auto listed = run(hub.limits(kModel)).window;
        REQUIRE(listed > 30'000);
        const auto kept = r.kv.values;
        r.net.script.emplace_back(provider::testing::fixture(name));
        REQUIRE_FALSE(ask(hub, kModel).has_value());
        CHECK(hub.known_limits(kModel).window == limit);
        CHECK(r.kv.values == kept); // the next lol starts from the model's own window

        // Another key under the same name is another tier.
        const auto use_key = [&hub](std::string key) {
            hub.reconfigure({config::Provider{.name = "openrouter",
                                              .profile = "",
                                              .url = std::string{kBase},
                                              .key = std::move(key)}},
                            {});
        };
        use_key("a-paid-key");
        CHECK(run(hub.limits(kModel)).window == listed);

        // An answer to the old key that comes after the change says nothing about the new one.
        r.net.script.emplace_back(provider::testing::fixture(name));
        r.net.on_stream = [&] { use_key("a-dearer-key"); };
        REQUIRE_FALSE(ask(hub, kModel).has_value());
        CHECK(run(hub.limits(kModel)).window == listed);
    }

    // A key that may send more than the model takes: the model's window stands.
    Rig r;
    auto hub = r.hub(false);
    constexpr auto kSmall = "openrouter/anthropic/claude-test"; // 200k
    REQUIRE(run(hub.limits(kSmall)).window == 200'000);
    r.net.script.emplace_back(response(
        429,
        R"({"error":{"message":"Request too large for x on tokens per min (TPM): Limit 800000, )"
        R"(Requested 900000."}})"));
    REQUIRE_FALSE(ask(hub, kSmall).has_value());
    CHECK(hub.known_limits(kSmall).window == 200'000);
}

TEST_CASE("hub: the window an overflow states is kept for the endpoint that said it",
          "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    constexpr auto kModel = "openrouter/z-ai/glm-5.3";
    constexpr std::string_view kMoved = "https://eu.openrouter.ai/api/v1";
    const auto listed = run(hub.limits(kModel)).window;
    const auto kept = [&r](std::string_view url) {
        return r.kv.values.contains("context:v3:openrouter:" + provider::endpoint_identity(url));
    };

    // The endpoint moves while the request is under way: the answer is not about the new one.
    r.net.script.emplace_back(provider::testing::fixture("moonshot/400-overflow.http"));
    r.net.on_stream = [&hub, kMoved] {
        hub.reconfigure({config::Provider{.name = "openrouter",
                                          .profile = "",
                                          .url = std::string{kMoved},
                                          .key = "not-a-key"}},
                        {});
    };
    REQUIRE_FALSE(ask(hub, kModel).has_value());
    CHECK(run(hub.limits(kModel)).window == listed);
    CHECK_FALSE(kept(kMoved));

    r.net.script.emplace_back(provider::testing::fixture("moonshot/400-overflow.http"));
    REQUIRE_FALSE(ask(hub, kModel).has_value());
    CHECK(hub.known_limits(kModel).window == 262'144);
    CHECK(kept(kMoved));
    CHECK_FALSE(kept(kBase));
}

TEST_CASE("hub: a window named in a 422 is learned as one in a 400 is", "[app][provider]") {
    // Failure first: only a 400 and a 413 taught one, so behind Together AI and Hugging Face's
    // text-generation-inference the next compaction was for the listed window again.
    constexpr auto kModel = "openrouter/z-ai/glm-5.3";
    for (const auto& [body, window] :
         {std::pair{R"({"error":{"message":"The input (45012 tokens) is longer than the model's )"
                    R"(context length (32768 tokens).","type":"invalid_request_error"}})",
                    32'768},
          std::pair{R"({"error":"Input validation error: `inputs` tokens + `max_new_tokens` must )"
                    R"(be <= 4096. Given: 4000 `inputs` tokens and 1000 `max_new_tokens`",)"
                    R"("error_type":"validation"})",
                    4096}}) {
        CAPTURE(body);
        Rig r;
        auto hub = r.hub(false);
        REQUIRE(run(hub.limits(kModel)).window > window);
        r.net.script.emplace_back(response(422, body));
        REQUIRE_FALSE(ask(hub, kModel).has_value());
        CHECK(hub.known_limits(kModel).window == window);
        CHECK(r.kv.values.contains("context:v3:openrouter:" + provider::endpoint_identity(kBase)));
    }

    // A 422 about the reply's length names a number too, and it is no window.
    Rig r;
    auto hub = r.hub(false);
    const auto listed = run(hub.limits(kModel)).window;
    const auto kept = r.kv.values;
    r.net.script.emplace_back(
        response(422,
                 R"({"error":"Input validation error: `max_new_tokens` must be <= 512. Given: )"
                 R"(1000","error_type":"validation"})"));
    REQUIRE_FALSE(ask(hub, kModel).has_value());
    CHECK(hub.known_limits(kModel).window == listed);
    CHECK(r.kv.values == kept);
}

TEST_CASE("hub: a learned window goes once the server shows that it is no more",
          "[app][provider]") {
    // Failure first: a llama-server started anew with a larger -c kept its old window for ever.
    constexpr auto kModel = "openrouter/z-ai/glm-5.3";
    Rig r;
    auto hub = r.hub(false);
    const auto listed = run(hub.limits(kModel)).window;
    const auto learn = [&] {
        r.net.script.emplace_back(response(
            400,
            R"({"error":{"code":400,"message":"request (9012 tokens) exceeds the available context )"
            R"(size (8192 tokens), try increasing it","type":"exceed_context_size_error"}})"));
        REQUIRE_FALSE(ask(hub, kModel).has_value());
        REQUIRE(hub.known_limits(kModel).window == 8192);
    };
    const auto answer = [&](int prompt, int cached) {
        r.net.script.emplace_back(response(
            200,
            std::format("data: {{\"choices\":[{{\"index\":0,\"delta\":{{\"content\":\"Hi\"}},"
                        "\"finish_reason\":\"stop\"}}]}}\n\ndata: {{\"choices\":[],\"usage\":{{"
                        "\"prompt_tokens\":{},\"completion_tokens\":1,\"prompt_tokens_details\":{{"
                        "\"cached_tokens\":{}}}}}}}\n\ndata: [DONE]\n\n",
                        prompt,
                        cached)));
        REQUIRE(ask(hub, kModel).has_value());
    };

    SECTION("it took a longer prompt") {
        learn();
        answer(8192, 8000);
        CHECK(hub.known_limits(kModel).window == 8192); // all of it, and no more
        answer(8193, 8000);
        CHECK(hub.known_limits(kModel).window == listed);
        Rig next; // the next lol
        next.kv.values = r.kv.values;
        auto later = next.hub(false);
        CHECK(run(later.limits(kModel)).window == listed);
    }
    SECTION("its list, read since, says another") {
        learn();
        r.clock.advance(provider::Catalog::kTtl);
        std::ignore = run(hub.refresh("openrouter")); // models.dev is down here
        REQUIRE(run(hub.models("openrouter")).has_value());
        CHECK(hub.known_limits(kModel).window == listed);
    }
    SECTION("a week has passed") {
        learn();
        r.clock.advance(std::chrono::hours{24 * 7});
        CHECK(hub.known_limits(kModel).window == listed);
    }
    SECTION("what a key may send in a minute is no window: a cached prompt may be longer") {
        r.net.script.emplace_back(provider::testing::fixture("openai/429-request-too-large.http"));
        REQUIRE_FALSE(ask(hub, kModel).has_value());
        answer(40'000, 39'000);
        CHECK(hub.known_limits(kModel).window == 30'000);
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

TEST_CASE("hub: a quota that is back too late is an error that says when, and whose it is",
          "[app][provider]") {
    Rig r;
    auto hub = r.hub(false);
    r.gauge.mark_exhausted(
        "openrouter", "z-ai/glm-5.3", r.clock.now() + std::chrono::hours{120}, "team plan");
    provider::Request request;
    request.model = "openrouter/z-ai/glm-5.3";
    request.longest_park = std::chrono::hours{1};
    RecordingSink sink;
    const auto failed = run(hub.stream(request, sink));
    REQUIRE_FALSE(failed.has_value());
    const auto said = provider::describe(failed.error());
    CHECK(said.starts_with("openrouter/z-ai/glm-5.3: 429 out of quota until "));
    CHECK(said.ends_with("(5d00h): team plan"));
    CHECK(slept(r) == std::chrono::seconds{0});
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
    CHECK(std::exchange(r.renewed, 0) == 1); // a first key is told too: the scrubber learns it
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
    app::Ledger ledger{{}, {}, {}, [&](const provider::Park& p) { parks.push_back(p.until); }};
    const provider::SystemTime reset{std::chrono::hours{1}};
    ledger.on_park({.until = reset, .model = "zai/glm"});
    ledger.on_park({.until = reset + std::chrono::seconds{2}, .model = "zai/glm"});
    CHECK(parks.size() == 1);
    ledger.on_park({.until = reset + std::chrono::hours{5}, .model = "zai/glm"});
    ledger.on_park({.until = reset, .model = "minimax/m4"}); // another model: news
    CHECK(parks.size() == 3);
    ledger.unpark(); // the user had it asked again: they hear how that went
    ledger.on_park({.until = reset, .model = "minimax/m4"});
    CHECK(parks.size() == 4);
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
    rig.kv.put("models.dev:v5", "{}");
    rig.kv.put("models.dev:v5:fetched", R"({"at":1,"etag":""})");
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

namespace {

// 127.0.0.1:9 (discard) refuses every connection; everything else is the router above.
class DeadThenRouter final : public provider::Transport {
public:
    OpenRouter& router;
    std::size_t dead_calls = 0;
    std::function<void()> on_dead; // runs once, at the next call to the dead host
    bool hangs = false;            // it takes the connection and answers nothing, for 5 s
    bool waited_out = false;       // and somebody waited that long
    bool up = false;               // it is a router as the other

    explicit DeadThenRouter(OpenRouter& r) : router(r) {}

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) override {
        if (!up && request.url.contains("127.0.0.1:9")) {
            ++dead_calls;
            if (auto hook = std::exchange(on_dead, nullptr)) {
                hook();
            }
            if (hangs) {
                if (co_await cancelled_in(std::chrono::seconds{5})) {
                    co_return std::unexpected(cancelled_call());
                }
                waited_out = true;
            }
            co_return std::unexpected(net_error(net::Code::connect, "connection refused"));
        }
        co_return co_await router.request(std::move(request));
    }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request request, net::OnChunk on_chunk) override {
        if (!up && request.url.contains("127.0.0.1:9")) {
            ++dead_calls;
            co_return std::unexpected(net_error(net::Code::connect, "connection refused"));
        }
        co_return co_await router.stream(std::move(request), std::move(on_chunk));
    }
};

constexpr std::string_view kDead = "http://127.0.0.1:9/v1";

struct FailoverRig {
    OpenRouter router;
    DeadThenRouter net{router};
    MemoryKv kv;
    FakeClock clock;
    provider::FuelGauge gauge;
    provider::Catalog catalog{net, kv, clock};
    Usage usage;
    agent::test::RecordingObserver seen;
    config::KeyResolver keys{
        [](std::string_view) -> std::optional<std::string> { return {}; },
        [](std::string_view) -> std::expected<std::string, config::Error> { return "k"; }};

    std::string dead_key = "literal-key";
    bool priced_only = false;
    std::chrono::milliseconds list_wait = std::chrono::minutes{1}; // a wait by accident shows

    app::ModelHub hub(std::vector<config::Fallback> fallbacks,
                      std::string dead_profile = "",
                      provider::RouterListener* listener = nullptr) {
        const std::string dead_name = dead_profile.empty() ? "dead" : dead_profile + ".dead";
        return app::ModelHub{
            {config::Provider{.name = dead_name,
                              .profile = std::move(dead_profile),
                              .url = std::string{kDead},
                              .key = dead_key},
             config::Provider{
                 .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k2"}},
            keys,
            app::HubDeps{.transport = net,
                         .cache = kv,
                         .clock = clock,
                         .gauge = gauge,
                         .catalog = catalog,
                         .listener = listener != nullptr ? listener : &usage,
                         .priced_only = priced_only,
                         .observer = &seen,
                         .fallbacks = std::move(fallbacks),
                         .roll = [] { return 0.0; },
                         .list_wait = list_wait}};
    }

    [[nodiscard]] std::vector<std::string> failovers() const {
        std::vector<std::string> out;
        std::ranges::copy_if(seen.notices, std::back_inserter(out), [](const std::string& n) {
            return n.starts_with("▶ failover");
        });
        return out;
    }
};

const std::vector<config::Fallback> kChain{
    {.ref = "dead/z-ai/glm-5.3", .then = {"openrouter/z-ai/glm-5.3"}}};

} // namespace

TEST_CASE("failover: without a fallback a dead host ends the call", "[app][provider][failover]") {
    FailoverRig r;
    auto hub = r.hub({});
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().kind == provider::ErrorKind::transport);
    CHECK(r.failovers().empty());
}

TEST_CASE("failover: a first key that cannot be read is told though a fallback fails, too",
          "[app][provider][failover]") {
    // Failure first: the 404 was all that came back, and nobody can put that right.
    FailoverRig r;
    r.dead_key = "$NOT_SET";
    auto hub = r.hub(kChain);
    r.router.script.emplace_back(response(404, "no such model"));
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().kind == provider::ErrorKind::unset);
    REQUIRE(reply.error().no_help.size() == 1);
    CHECK(reply.error().no_help.front().status == 404);
}

TEST_CASE("hub: a provider entry the config changed is used at the next call, its fallbacks too",
          "[app][provider]") {
    FailoverRig r;
    auto hub = r.hub({});
    REQUIRE_FALSE(ask(hub, "dead/z-ai/glm-5.3").has_value()); // its URL is wrong
    const auto dead_calls = r.net.dead_calls;

    // The entry now names a host that answers; [fallback] gains a row.
    hub.reconfigure(
        {config::Provider{.name = "dead", .profile = "", .url = std::string{kBase}, .key = "k"},
         config::Provider{
             .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k2"}},
        {{.ref = "openrouter/z-ai/glm-5.3", .then = {"dead/z-ai/glm-5.3"}}});
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "dead");
    CHECK(r.net.dead_calls == dead_calls); // the old URL is asked no more
    CHECK(hub.chain("openrouter/z-ai/glm-5.3") ==
          std::vector<std::string>{"openrouter/z-ai/glm-5.3", "dead/z-ai/glm-5.3"});
    CHECK(hub.providers()->front().url == kBase);

    // A provider the config dropped is unknown from then on.
    hub.reconfigure(
        {config::Provider{
            .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k2"}},
        {});
    const auto gone = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE_FALSE(gone.has_value());
    CHECK(gone.error().kind == provider::ErrorKind::config);
    CHECK(hub.chain("openrouter/z-ai/glm-5.3").size() == 1);
}

TEST_CASE("hub: a reload during a request takes its chain again, never the old one",
          "[app][provider][failover]") {
    FailoverRig r;
    auto hub = r.hub(kChain);                           // dead, then openrouter/z-ai/glm-5.3
    REQUIRE(ask(hub, "dead/z-ai/glm-5.3").has_value()); // the fallback answers; lists read once
    // While the next request probes `dead`, a reload drops the fallback; both providers stay.
    bool reloaded = false;
    r.net.on_dead = [&] {
        hub.reconfigure(
            {config::Provider{
                 .name = "dead", .profile = "", .url = std::string{kDead}, .key = "literal-key"},
             config::Provider{
                 .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k2"}},
            {});
        reloaded = true;
    };
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE(reloaded);
    CHECK_FALSE(reply.has_value()); // before: the old chain's fallback answered it
}

TEST_CASE("hub: a 401 from an endpoint a reload retired is never sent there again",
          "[app][provider]") {
    OpenRouter router;
    router.script.push_back(response(401, R"({"error":"key revoked"})"));

    // Every request goes to the one fake; which URL each stream was sent to is kept.
    struct Hooked final : provider::Transport {
        OpenRouter& to;
        std::vector<std::string> streamed;
        std::function<void()> on_stream;

        explicit Hooked(OpenRouter& o) : to(o) {}

        boost::asio::awaitable<std::expected<net::Response, net::Error>>
        request(net::Request request) override {
            co_return co_await to.request(std::move(request));
        }

        boost::asio::awaitable<std::expected<net::Response, net::Error>>
        stream(net::Request request, net::OnChunk on_chunk) override {
            streamed.push_back(request.url);
            if (auto hook = std::exchange(on_stream, nullptr)) {
                hook();
            }
            co_return co_await to.stream(std::move(request), std::move(on_chunk));
        }
    } net{router};

    MemoryKv kv;
    FakeClock clock;
    provider::FuelGauge gauge;
    provider::Catalog catalog{net, kv, clock};
    int keys_given = 0;
    config::KeyResolver keys{
        [](std::string_view) -> std::optional<std::string> { return {}; },
        [&keys_given](std::string_view) -> std::expected<std::string, config::Error> {
            return std::format("key-{}", ++keys_given); // renewable
        }};
    constexpr std::string_view kOld = "https://old.example/api/v1";
    app::ModelHub hub{
        {config::Provider{.name = "alt", .profile = "", .url = std::string{kOld}, .key = "!k"}},
        keys,
        app::HubDeps{
            .transport = net, .cache = kv, .clock = clock, .gauge = gauge, .catalog = catalog}};
    // The first stream reaches the old URL; meanwhile a reload moves `alt`, and the old URL
    // answers 401.
    net.on_stream = [&] {
        hub.reconfigure({config::Provider{
                            .name = "alt", .profile = "", .url = std::string{kBase}, .key = "!k"}},
                        {});
    };
    REQUIRE(ask(hub, "alt/z-ai/glm-5.3").has_value());
    REQUIRE(net.streamed.size() == 2);
    CHECK(net.streamed[0].starts_with(kOld));
    CHECK(net.streamed[1].starts_with(kBase)); // before: the retired endpoint, a second time
}

namespace {

// Runs a hook at the next notice: the one place a reload says something before it is done.
struct OnNotice final : agent::Observer {
    std::function<void()> hook;

    void on_notice(std::string_view /*text*/) override {
        if (auto run_it = std::exchange(hook, nullptr)) {
            run_it();
        }
    }
};

} // namespace

TEST_CASE("hub: a request while a reload publishes has the chain both configs name",
          "[app][provider][failover]") {
    FailoverRig r;
    OnNotice told;
    const std::vector<config::Provider> both{
        config::Provider{
            .name = "dead", .profile = "", .url = std::string{kDead}, .key = "literal-key"},
        config::Provider{
            .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k2"}};
    app::ModelHub hub{both,
                      r.keys,
                      app::HubDeps{.transport = r.net,
                                   .cache = r.kv,
                                   .clock = r.clock,
                                   .gauge = r.gauge,
                                   .catalog = r.catalog,
                                   .observer = &told,
                                   .fallbacks = kChain}};
    REQUIRE(ask(hub, "dead/z-ai/glm-5.3").has_value()); // the fallback answers
    // The new config keeps the row, after one that does not fit: its notice comes mid-reload.
    std::optional<std::expected<provider::Message, provider::Error>> during;
    told.hook = [&] { during = ask(hub, "dead/z-ai/glm-5.3"); };
    hub.reconfigure(both, {{.ref = "nope/x", .then = {"openrouter/z-ai/glm-5.3"}}, kChain[0]});
    REQUIRE(during.has_value());
    CHECK((during.has_value() &&
           during->has_value())); // before: fallbacks cleared until the rows were set again
    CHECK(hub.chain("dead/z-ai/glm-5.3").size() == 2);
}

TEST_CASE("hub: a probe that fails while a reload moves the endpoint is tried at the new one",
          "[app][provider]") {
    FailoverRig r;
    auto hub = r.hub({});
    REQUIRE_FALSE(ask(hub, "dead/z-ai/glm-5.3").has_value()); // its list was asked for once
    bool reloaded = false;
    r.net.on_dead = [&] { // the next probe of the old URL, the request's only member
        hub.reconfigure(
            {config::Provider{.name = "dead", .profile = "", .url = std::string{kBase}, .key = "k"},
             config::Provider{
                 .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k2"}},
            {});
        reloaded = true;
    };
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE(reloaded);
    CHECK(reply.has_value()); // before: the old URL's probe error, though the new one answers
}

TEST_CASE("hub: a retry after a key renewal takes the chain the config has now",
          "[app][provider][failover]") {
    OpenRouter router;
    constexpr std::string_view kAlt = "https://alt.example/api/v1";

    // Streams to `alt` are refused (401); the router's refuse the first time, then answer.
    struct Refusing final : provider::Transport {
        OpenRouter& to;
        std::vector<std::string> streamed;
        std::function<void()> on_alt; // once, at the first stream to `alt`

        explicit Refusing(OpenRouter& o) : to(o) {}

        boost::asio::awaitable<std::expected<net::Response, net::Error>>
        request(net::Request request) override {
            co_return co_await to.request(std::move(request));
        }

        boost::asio::awaitable<std::expected<net::Response, net::Error>>
        stream(net::Request request, net::OnChunk on_chunk) override {
            streamed.push_back(request.url);
            if (request.url.contains("alt.example")) {
                if (auto hook = std::exchange(on_alt, nullptr)) {
                    hook();
                }
                co_return response(401, R"({"error":"key revoked"})");
            }
            co_return co_await to.stream(std::move(request), std::move(on_chunk));
        }
    } net{router};

    router.script.push_back(response(401, R"({"error":"key expired"})"));

    MemoryKv kv;
    FakeClock clock;
    provider::FuelGauge gauge;
    provider::Catalog catalog{net, kv, clock};
    int keys_given = 0;
    config::KeyResolver keys{
        [](std::string_view) -> std::optional<std::string> { return {}; },
        [&keys_given](std::string_view) -> std::expected<std::string, config::Error> {
            return std::format("key-{}", ++keys_given); // renewable
        }};
    const std::vector<config::Provider> both{
        config::Provider{.name = "alt", .profile = "", .url = std::string{kAlt}, .key = "!a"},
        config::Provider{
            .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "!o"}};
    app::ModelHub hub{both,
                      keys,
                      app::HubDeps{.transport = net,
                                   .cache = kv,
                                   .clock = clock,
                                   .gauge = gauge,
                                   .catalog = catalog,
                                   .fallbacks = {{.ref = "alt/z-ai/glm-5.3",
                                                  .then = {"openrouter/z-ai/glm-5.3"}}}}};
    // alt refuses; while it does, a reload drops the fallback (both entries stay). alt's key is
    // renewed, and refused again. The fallback, which the call began with, refuses too.
    net.on_alt = [&] { hub.reconfigure(both, {}); };
    const auto reply = ask(hub, "alt/z-ai/glm-5.3");
    CHECK_FALSE(reply.has_value()); // alt alone, as the config says now
    // Two keys of alt, the second its renewal, and one of the fallback...
    CHECK(keys_given == 3);
    // ...so the retry went to alt, which the config still names, and the dropped fallback is not
    // asked a second time. Once it was: alt, openrouter, openrouter (and the fallback answered).
    REQUIRE(net.streamed.size() == 3);
    CHECK(net.streamed[0].starts_with(kAlt));
    CHECK(net.streamed[1].starts_with(kAlt));
    CHECK(net.streamed[2].starts_with(kBase));
}

TEST_CASE("hub: a renewed key reaches every dialect of the provider", "[app][provider]") {
    Rig r;
    r.key = "!token";
    auto hub = r.hub(false);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());          // its Chat connection
    REQUIRE(ask(hub, "openrouter/anthropic/claude-test").has_value()); // its Anthropic one
    CHECK(std::exchange(r.renewed, 0) == 1);                           // one key for both
    r.printed = "token-2";
    r.net.script.emplace_back(response(401, "expired"));
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value()); // renewed on Chat
    REQUIRE(r.renewed == 1);
    const auto sent = r.net.requests.size();
    REQUIRE(ask(hub, "openrouter/anthropic/claude-test").has_value());
    REQUIRE(r.net.requests.size() == sent + 1); // one try: no 401 of its own
    CHECK(std::ranges::any_of(r.net.requests.back().headers,
                              [](const auto& h) { return h.value.contains("token-2"); }));
    CHECK(r.renewed == 1); // before: Anthropic still sent token-1
}

namespace {

// `main` has a `!command` for a key, and `spare` stands in for it.
struct KeyRig {
    OpenRouter net;
    MemoryKv kv;
    FakeClock clock;
    provider::FuelGauge gauge;
    provider::Catalog catalog{net, kv, clock};
    Usage usage;
    agent::test::RecordingObserver seen;
    std::atomic<int> runs = 0;        // of the command, this one included
    std::function<void()> on_new_key; // where lol's scrubber learns it
    config::CommandRunner command = [this](std::string_view) {
        return std::format("token-{}", runs.load());
    };
    config::KeyResolver keys{
        [](std::string_view) -> std::optional<std::string> { return "from-the-environment"; },
        [this](std::string_view line) {
            ++runs;
            return command(line);
        }};
    std::vector<config::Provider> both{
        config::Provider{
            .name = "main", .profile = "", .url = "https://main.example/v1", .key = "!token"},
        config::Provider{
            .name = "spare", .profile = "", .url = std::string{kBase}, .key = "a-literal"}};
    std::vector<config::Fallback> chain{
        {.ref = "main/z-ai/glm-5.3", .then = {"spare/z-ai/glm-5.3"}}};

    app::ModelHub hub(boost::asio::any_io_executor blocking = {},
                      std::chrono::milliseconds key_wait = std::chrono::seconds{5}) {
        return app::ModelHub{both,
                             keys,
                             app::HubDeps{.transport = net,
                                          .cache = kv,
                                          .clock = clock,
                                          .gauge = gauge,
                                          .catalog = catalog,
                                          .blocking = std::move(blocking),
                                          .listener = &usage,
                                          .observer = &seen,
                                          .on_new_key =
                                              [this] {
                                                  if (on_new_key) {
                                                      on_new_key();
                                                  }
                                              },
                                          .fallbacks = chain,
                                          .roll = [] { return 0.0; },
                                          .list_wait = std::min<std::chrono::milliseconds>(
                                              key_wait, std::chrono::seconds{5}),
                                          .key_wait = key_wait}};
    }

    void refuse(int calls) {
        for (int i = 0; i < calls; ++i) {
            net.script.emplace_back(response(401, "expired"));
        }
    }

    // Who the model calls went to, with which key; and forgets them.
    std::vector<std::string> calls() {
        std::vector<std::string> out;
        for (const auto& request : std::exchange(net.requests, {})) {
            if (request.url.ends_with("/chat/completions")) {
                out.push_back(std::format(
                    "{} {}",
                    request.url.contains("main.example") ? "main" : "spare",
                    net::find_header(request.headers, "authorization").value_or("no key")));
            }
        }
        return out;
    }
};

constexpr const char* kKeyed = "main/z-ai/glm-5.3";

using Calls = std::vector<std::string>;

// All streams on one thread, and key commands on the pool, which hang until they are let go once
// `stuck` is set: from the start, or once the first key of `main` is in use (`first_key`).
struct HungKeyRig : KeyRig {
    std::atomic<bool> stuck = false;
    std::atomic<bool> hangs = false; // one does
    std::function<void()> on_hang;   // on its thread
    std::counting_semaphore<> let_go{0};
    boost::asio::io_context io;
    boost::asio::thread_pool pool;
    app::ModelHub hub;

    explicit HungKeyRig(bool fallback,
                        std::chrono::milliseconds key_wait = std::chrono::hours{1},
                        std::size_t threads = 1,
                        bool first_key = true)
        : pool(threads), hub(KeyRig::hub(pool.get_executor(), key_wait)) {
        if (!fallback) {
            hub.reconfigure(both, {});
        }
        command = [this](std::string_view) {
            const auto key = std::format("token-{}", runs.load());
            if (stuck) {
                hangs = true;
                if (on_hang) {
                    on_hang();
                }
                (void)let_go.try_acquire_for(std::chrono::seconds{10}); // for a loaded machine
                hangs = false;
            }
            return key;
        };
        if (first_key) {
            REQUIRE(ask(kKeyed).has_value());
            CHECK(calls() == Calls{"main Bearer token-1"});
        }
        stuck = true;
    }

    HungKeyRig(const HungKeyRig&) = delete;
    HungKeyRig& operator=(const HungKeyRig&) = delete;
    HungKeyRig(HungKeyRig&&) = delete;
    HungKeyRig& operator=(HungKeyRig&&) = delete;

    ~HungKeyRig() { finish(); }

    void finish() {
        let_go.release(8);
        pool.join();
    }

    boost::asio::awaitable<Reply> call(std::string model) {
        provider::Request request;
        request.model = std::move(model);
        request.max_tokens = 10;
        RecordingSink sink;
        co_return co_await hub.stream(request, sink);
    }

    Reply ask(std::string model) { return lol::test::net::run(io, call(std::move(model))); }
};

} // namespace

TEST_CASE("hub: a command key that ran out is fetched again before anybody stands in",
          "[app][provider][failover]") {
    // Failure first: the fallback answered, so the key was never fetched again and every later call
    // was refused and handed over too.
    KeyRig r;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    CHECK(r.calls() == Calls{"main Bearer token-1"});
    r.refuse(1);
    for (int i = 0; i < 4; ++i) {
        r.net.script.emplace_back(response(503, "busy"));
    }
    const auto reply = ask(hub, kKeyed);
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "main");
    CHECK(r.runs == 2);
    // The 401 cost none of the quick tries: all four waits are still there.
    using std::chrono::seconds;
    CHECK(r.clock.sleeps ==
          std::vector<std::chrono::milliseconds>{seconds{1}, seconds{2}, seconds{4}, seconds{8}});
    CHECK(r.calls() == Calls{"main Bearer token-1",
                             "main Bearer token-2",
                             "main Bearer token-2",
                             "main Bearer token-2",
                             "main Bearer token-2",
                             "main Bearer token-2"});
    CHECK(r.seen.notices.empty()); // no switch
    REQUIRE(r.usage.records.size() == 2);
    CHECK(r.usage.records.back().provider == "main");

    REQUIRE(ask(hub, kKeyed).has_value());
    CHECK(r.calls() == Calls{"main Bearer token-2"});
}

TEST_CASE("hub: a tiny request refused for its key has the key renewed, and says nothing else",
          "[app][provider]") {
    const bool new_one = GENERATE(true, false);
    CAPTURE(new_one);
    KeyRig r;
    r.clock.cancel_from = 60;
    auto hub = r.hub();
    hub.reconfigure(r.both, {}); // nobody stands in
    REQUIRE(ask(hub, kKeyed).has_value());
    if (!new_one) {
        r.command = [](std::string_view) { return std::string{"token-1"}; };
    }
    (void)r.calls();
    r.net.by_request = [](const net::Request& request) -> std::optional<net::Response> {
        if (request.body.contains(kPoison)) {
            return response(500, "oops");
        }
        const auto key = net::find_header(request.headers, "authorization");
        return key == "Bearer token-1" ? std::optional{response(401, "expired")} : std::nullopt;
    };
    const auto reply = send(hub, holding(kPoison, kKeyed));
    REQUIRE_FALSE(reply.has_value());
    CHECK(r.runs == 2); // once a call, whoever was refused
    const auto calls = r.calls();
    REQUIRE_FALSE(calls.empty());
    if (new_one) {
        CHECK(provider::describe(reply.error()).contains("it answers other requests"));
        CHECK(calls.back() == "main Bearer token-2");
    } else { // a 401 is no answer to the question: it is waited for as before
        CHECK(reply.error().kind == provider::ErrorKind::cancelled);
    }
}

TEST_CASE("hub: a fallback's own key is fetched again too", "[app][provider][failover]") {
    KeyRig r;
    std::swap(r.both[0].key, r.both[1].key);
    auto hub = r.hub();
    r.refuse(2);
    const auto reply = ask(hub, kKeyed);
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "spare");
    CHECK(r.runs == 2);
    CHECK(r.calls() ==
          Calls{"main Bearer a-literal", "spare Bearer token-1", "spare Bearer token-2"});
    CHECK(r.seen.notices.size() == 1);
}

TEST_CASE("hub: no key is fetched for a fallback that a reload dropped",
          "[app][provider][failover]") {
    KeyRig r;
    std::swap(r.both[0].key, r.both[1].key);
    auto hub = r.hub();
    r.refuse(2);
    r.net.on_stream = [&] { hub.reconfigure(r.both, {}); };
    CHECK_FALSE(ask(hub, kKeyed).has_value());
    CHECK(r.runs == 1); // the key the call began with
    CHECK(r.calls() == Calls{"main Bearer a-literal", "spare Bearer token-1"});
}

TEST_CASE("hub: each of a chain may have a new key in one call", "[app][provider][failover]") {
    // Failure first: the first model had one and was down all the same, so the 401 of the fallback
    // ended the call.
    KeyRig r;
    r.both[1].key = "!another";
    auto hub = r.hub();
    r.refuse(1);
    for (int i = 0; i < 5; ++i) {
        r.net.script.emplace_back(response(503, "busy"));
    }
    r.refuse(1);
    const auto reply = ask(hub, kKeyed);
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "spare");
    CHECK(r.runs == 4); // each a first one and a new one
    const auto calls = r.calls();
    REQUIRE(calls.size() == 8);
    CHECK(calls[1] == "main Bearer token-2");
    CHECK(calls[6] == "spare Bearer token-3");
    CHECK(calls[7] == "spare Bearer token-4");
}

TEST_CASE("hub: a command key that ran out before its provider was first asked is fetched again",
          "[app][provider][failover]") {
    // Failure first: the 401 to the probe, or to the model list, ended it, and the next one sent
    // the same key again.
    KeyRig r;
    r.net.expired = "token-1";

    SECTION("the probe") {
        r.chain.clear();
        auto hub = r.hub();
        REQUIRE(ask(hub, kKeyed).has_value());
        CHECK(r.calls() == Calls{"main Bearer token-2"});
    }

    SECTION("the list, when the probe's answer is known") {
        r.kv.put(provider::probe_cache_key("main", r.both[0].url), R"({"openai_chat":true})");
        auto hub = r.hub();
        CHECK(run(hub.models("main")).has_value());
    }

    SECTION("the command has no other: the fallback answers") {
        r.command = [](std::string_view) { return "token-1"; };
        auto hub = r.hub();
        const auto reply = ask(hub, kKeyed);
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "spare");
    }

    CHECK(r.runs == 2);
}

TEST_CASE("hub: a reload that gives another key command allows it a new key in the same call",
          "[app][provider][failover]") {
    // Failure first: the provider had its new key for this call, from the command it had before.
    KeyRig r;
    r.chain.clear();
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    auto other = r.both;
    other[0].key = "!another";
    r.net.on_stream = [&] { // refused, and again with the new key, while the config is read again
        r.net.on_stream = [&] { hub.reconfigure(other, {}); };
    };
    r.refuse(1);
    for (int i = 0; i < 5; ++i) {
        r.net.script.emplace_back(response(503, "busy"));
    }
    r.refuse(1);
    REQUIRE(ask(hub, kKeyed).has_value());
    CHECK(r.runs == 4); // each command a first key and a new one
    CHECK(r.calls().back() == "main Bearer token-4");
}

TEST_CASE("hub: a 401 that no new key cures goes to the fallback at once",
          "[app][provider][failover]") {
    KeyRig r;

    SECTION("a key that is no command") {
        r.both[0].key = GENERATE("a-key", "$MAIN_KEY");
        auto hub = r.hub();
        r.refuse(1);
        const auto reply = ask(hub, kKeyed);
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "spare");
        CHECK(r.runs == 0);
        CHECK(r.calls().size() == 2);
    }

    SECTION("the new key is refused as well: one a call") {
        auto hub = r.hub();
        r.refuse(2);
        const auto reply = ask(hub, kKeyed);
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "spare");
        CHECK(r.runs == 2);
        CHECK(r.calls() ==
              Calls{"main Bearer token-1", "main Bearer token-2", "spare Bearer a-literal"});
    }

    SECTION("the command has no other key, and is left alone for a minute") {
        r.command = [](std::string_view) { return "token-1"; };
        auto hub = r.hub();
        for (int call = 0; call < 3; ++call) {
            r.refuse(1);
            const auto reply = ask(hub, kKeyed);
            REQUIRE(reply.has_value());
            CHECK(reply->provider == "spare");
            CHECK(r.runs == 2); // read at the start, and asked again once
            CHECK(r.calls() == Calls{"main Bearer token-1", "spare Bearer a-literal"});
        }
        r.command = [](std::string_view) { return "token-9"; };
        r.clock.advance(std::chrono::minutes{1});
        r.refuse(1);
        const auto reply = ask(hub, kKeyed);
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "main");
        CHECK(r.runs == 3);
    }

    CHECK(r.clock.sleeps.empty());
}

TEST_CASE("hub: a key command that hangs or fails is given up once, and nobody hears its output",
          "[app][provider][failover]") {
    const lol::test::TempDir dir;
    REQUIRE(app::log::open(dir.path(), config::Scrubber{std::vector<std::string>{}}));
    KeyRig r;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    const std::string end = GENERATE("sleep 60", "exit 3");
    r.command = [run = config::shell_runner({}, std::chrono::milliseconds{200}),
                 end](std::string_view) {
        return run("echo its-output; echo its-output >&2; " + end);
    };
    for (int call = 0; call < 2; ++call) {
        r.refuse(1);
        const auto reply = ask(hub, kKeyed);
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "spare");
        CHECK(r.runs == 2); // not once more for the second call
    }
    app::log::close();
    std::ifstream file{dir / "lol.log"};
    const std::string logged{std::istreambuf_iterator<char>{file}, {}};
    CHECK(logged.contains("main refused its key"));
    CHECK_FALSE(logged.contains("its-output"));
    CHECK(std::ranges::none_of(r.seen.notices,
                               [](const auto& n) { return n.contains("its-output"); }));
}

TEST_CASE("hub: a key command that hangs holds no other call up",
          "[app][provider][failover][concurrency]") {
    // Failure first: it ran on the thread of the streams, so none of them moved until it ended.
    HungKeyRig r{false};
    std::optional<Reply> other;
    bool hung = false;
    r.on_hang = [&] {
        boost::asio::co_spawn(
            r.io, r.call("spare/z-ai/glm-5.3"), [&](const std::exception_ptr&, Reply reply) {
                other = std::move(reply);
                hung = r.hangs;
                r.let_go.release();
            });
    };
    r.refuse(1);
    const auto reply = r.ask(kKeyed);
    CHECK(hung);
    CHECK((other && other->has_value()));
    REQUIRE(reply.has_value()); // nobody stands in, so it waited for the key
    CHECK(reply->provider == "main");
    CHECK(r.calls() ==
          Calls{"main Bearer token-1", "spare Bearer a-literal", "main Bearer token-2"});
}

TEST_CASE("hub: an Esc while a key command hangs ends the call",
          "[app][provider][failover][concurrency]") {
    HungKeyRig r{GENERATE(true, false)};
    boost::asio::cancellation_signal esc;
    r.on_hang = [&] {
        boost::asio::post(r.io, [&] { esc.emit(boost::asio::cancellation_type::terminal); });
    };
    r.refuse(1);
    std::exception_ptr ended;
    bool hung = false;
    boost::asio::co_spawn(
        r.io,
        r.call(kKeyed),
        boost::asio::bind_cancellation_slot(esc.slot(), [&](std::exception_ptr e, const Reply&) {
            ended = std::move(e);
            hung = r.hangs;
        }));
    r.io.restart();
    r.io.run();
    CHECK(ended);
    CHECK(hung);
    CHECK(r.calls() == Calls{"main Bearer token-1"}); // nobody else is asked
    CHECK(r.seen.notices.empty());
}

TEST_CASE("hub: a fallback answers while the key command hangs, and its key is used once it comes",
          "[app][provider][failover][concurrency]") {
    HungKeyRig r{true, std::chrono::milliseconds{20}};
    for (int call = 0; call < 2; ++call) {
        r.refuse(1);
        const auto reply = r.ask(kKeyed);
        CHECK(r.hangs);
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "spare");
        CHECK(r.calls() == Calls{"main Bearer token-1", "spare Bearer a-literal"});
    }
    CHECK(r.runs == 2);
    r.finish();
    const auto reply = r.ask(kKeyed);
    REQUIRE(reply.has_value());
    CHECK(r.calls() == Calls{"main Bearer token-2"});
    CHECK(r.runs == 2);
}

TEST_CASE("hub: key commands that hang hold one thread of the pool, however many",
          "[app][provider][failover][concurrency]") {
    HungKeyRig r{false, std::chrono::hours{1}, 2};
    r.stuck = false;
    r.both[1].key = "!another";
    r.hub.reconfigure(r.both, {});
    REQUIRE(r.ask("spare/z-ai/glm-5.3").has_value());
    r.stuck = true;
    bool room = false;
    std::optional<Reply> other;
    boost::asio::steady_timer due(r.io);
    r.on_hang = [&, first = true]() mutable {
        if (!std::exchange(first, false)) {
            return;
        }
        boost::asio::co_spawn(
            r.io, r.call("spare/z-ai/glm-5.3"), [&](const std::exception_ptr&, Reply reply) {
                other = std::move(reply);
            });
        // Once its key is refused as well, and its command is due.
        due.expires_after(std::chrono::milliseconds{50});
        due.async_wait([&](const boost::system::error_code&) {
            boost::asio::post(r.pool, [&] { // any other work of lol
                room = r.hangs;
                r.let_go.release(2);
            });
        });
    };
    r.refuse(2);
    CHECK(r.ask(kKeyed).has_value());
    CHECK((other && other->has_value()));
    CHECK(room);
    CHECK(r.runs == 4);
}

TEST_CASE("hub: a reload does not wait for a key command that hangs",
          "[app][provider][failover][concurrency]") {
    HungKeyRig r{false};
    auto moved = r.both;
    moved[0].url = "https://main.example/v2";
    r.on_hang = [&] { r.hub.reconfigure(moved, {}); };
    bool hung = false;
    r.net.on_stream = [&] { r.net.on_stream = [&] { hung = r.hangs; }; };
    r.refuse(1);
    const auto reply = r.ask(kKeyed);
    REQUIRE(reply.has_value());
    CHECK(hung); // the call went on at the new URL, with the key that is known
    CHECK(r.net.requests.back().url.starts_with(moved[0].url));
    CHECK(r.calls() == Calls{"main Bearer token-1", "main Bearer token-1"});
}

TEST_CASE("hub: a first key whose command hangs holds no other call up",
          "[app][provider][failover][concurrency]") {
    // Failure first: it was fetched on the thread of the streams, at each connect.
    HungKeyRig r{false, std::chrono::hours{1}, 1, false};
    std::optional<Reply> other;
    bool hung = false;
    r.on_hang = [&] {
        boost::asio::co_spawn(
            r.io, r.call("spare/z-ai/glm-5.3"), [&](const std::exception_ptr&, Reply reply) {
                other = std::move(reply);
                hung = r.hangs;
                r.let_go.release();
            });
    };
    const auto reply = r.ask(kKeyed);
    CHECK(hung);
    CHECK((other && other->has_value()));
    REQUIRE(reply.has_value()); // nobody stands in, so it waited for the key
    CHECK(r.calls() == Calls{"spare Bearer a-literal", "main Bearer token-1"});
    CHECK(r.runs == 1);
}

TEST_CASE("hub: a first key is used by nobody before the scrubber has it",
          "[app][provider][failover][concurrency]") {
    // Failure first: a list asked for meanwhile, as `/model` does, took it from the resolver, which
    // has it a moment earlier, and sent it out while what comes back could not be masked yet.
    HungKeyRig r{false, std::chrono::hours{1}, 1, false};
    r.stuck = false;
    std::atomic<bool> told = false;
    std::optional<bool> early;
    bool listed = false;
    r.net.on_list = [&] { early = !told; }; // the first request that is sent with it
    r.on_new_key = [&] {
        boost::asio::co_spawn(
            r.io, r.hub.models("main"), [&](const std::exception_ptr&, const auto& models) {
                listed = models.has_value();
            });
        std::this_thread::sleep_for(std::chrono::milliseconds{50}); // room for it to be early
        told = true;
    };
    CHECK(r.ask(kKeyed).has_value());
    CHECK(listed);
    CHECK(early == false);
    CHECK(r.runs == 1);
}

TEST_CASE("hub: an Esc while a first key's command hangs ends the call",
          "[app][provider][failover][concurrency]") {
    HungKeyRig r{GENERATE(true, false), std::chrono::hours{1}, 1, false};
    boost::asio::cancellation_signal esc;
    r.on_hang = [&] {
        boost::asio::post(r.io, [&] { esc.emit(boost::asio::cancellation_type::terminal); });
    };
    std::exception_ptr ended;
    bool hung = false;
    boost::asio::co_spawn(
        r.io,
        r.call(kKeyed),
        boost::asio::bind_cancellation_slot(esc.slot(), [&](std::exception_ptr e, const Reply&) {
            ended = std::move(e);
            hung = r.hangs;
        }));
    r.io.restart();
    r.io.run();
    CHECK(ended);
    CHECK(hung);
    CHECK(r.calls().empty()); // nobody else is asked
    CHECK(r.seen.notices.empty());
}

TEST_CASE("hub: a fallback answers while a first key's command hangs",
          "[app][provider][failover][concurrency]") {
    HungKeyRig r{true, std::chrono::milliseconds{20}, 1, false};
    for (int call = 0; call < 2; ++call) {
        const auto reply = r.ask(kKeyed);
        CHECK(r.hangs);
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "spare");
        CHECK(r.calls() == Calls{"spare Bearer a-literal"});
    }
    r.finish();
    REQUIRE(r.ask(kKeyed).has_value());
    CHECK(r.calls() == Calls{"main Bearer token-1"});
    CHECK(r.runs == 1);
}

TEST_CASE("hub: why a first key did not come is told", "[app][provider][failover]") {
    KeyRig r;
    r.chain.clear();
    r.command = [](std::string_view) {
        return std::unexpected(config::Error{.code = config::Code::command_failed,
                                             .message = "a `!command` key exited 3",
                                             .fix = "run it in a shell"});
    };
    auto hub = r.hub();
    const auto reply = ask(hub, kKeyed);
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().message == "a `!command` key exited 3");
    CHECK(reply.error().fix == "run it in a shell");
    CHECK(r.calls().empty());
}

TEST_CASE("hub: a connection made while the key is renewed has the new one",
          "[app][provider][failover]") {
    // Failure first: it was made with the key read before its probe, and kept that until lol ended:
    // the key in use was another one already, so nobody gave it a new one.
    KeyRig r;
    r.chain.clear();
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value()); // the Chat connection
    r.kv.values.clear();                   // so that the next one is probed for again
    r.net.on_list = [&] {
        r.refuse(1);
        REQUIRE(ask(hub, kKeyed).has_value()); // token-1 ran out
    };
    REQUIRE(ask(hub, "main/anthropic/claude-test").has_value()); // the Anthropic one
    CHECK(r.runs == 2);
    CHECK(std::ranges::any_of(r.net.requests.back().headers,
                              [](const auto& h) { return h.value.contains("token-2"); }));
}

TEST_CASE("hub: a key command is run again at once when all that stand in are out of quota",
          "[app][provider][failover]") {
    // Failure first: signed in again within the minute, and the call still ended with the 401.
    KeyRig r;
    r.command = [](std::string_view) { return "token-1"; };
    auto hub = r.hub();
    r.refuse(1);
    REQUIRE(ask(hub, kKeyed).has_value());
    CHECK(r.runs == 2);
    r.gauge.mark_exhausted("spare", "z-ai/glm-5.3", r.clock.now() + std::chrono::hours{1});
    r.clock.advance(std::chrono::seconds{20});
    r.command = [](std::string_view) { return "token-9"; };
    r.refuse(1);
    const auto reply = ask(hub, kKeyed);
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "main");
    CHECK(r.runs == 3);
}

TEST_CASE("hub: calls whose key is refused together run its command once",
          "[app][provider][failover]") {
    KeyRig r;
    if (GENERATE(true, false)) {
        r.chain.clear();
    }
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    CHECK(r.calls().size() == 1);
    // The second call goes out while the first one is under way. It is refused and renews the key;
    // then comes the 401 to the first, which went out with the old one.
    r.refuse(1);
    r.net.script.emplace_back(fixture("openrouter/text.sse"));
    r.refuse(1);
    std::optional<std::expected<provider::Message, provider::Error>> second;
    r.net.on_stream = [&] { second = ask(hub, kKeyed); };
    const auto first = ask(hub, kKeyed);
    REQUIRE(first.has_value());
    CHECK(first->provider == "main");
    REQUIRE(second.has_value());
    CHECK((second.has_value() && second->has_value()));
    CHECK(r.runs == 2);
    CHECK(r.calls() == Calls{"main Bearer token-1",
                             "main Bearer token-1",
                             "main Bearer token-2",
                             "main Bearer token-2"});
}

TEST_CASE("failover: a fallback is asked nothing before a call needs it",
          "[app][provider][failover]") {
    // Failure first: its list was read before the first request, so a host that hangs held up a
    // run that never needed it.
    FailoverRig r;
    auto hub = r.hub({{.ref = "openrouter/z-ai/glm-5.3",
                       .then = {"openrouter/anthropic/claude-test", "dead/z-ai/glm-5.3"}}});
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(r.net.dead_calls == 0);
    CHECK(r.failovers().empty());

    // Nor while another before it answers.
    r.router.script.emplace_back(response(403, "no"));
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->model == "anthropic/claude-test");
    CHECK(r.net.dead_calls == 0);
    CHECK(r.failovers().size() == 1);

    // Needed at last, it does not answer: the call ends with the answers there were, in order.
    r.router.script.emplace_back(response(403, "no"));
    r.router.script.emplace_back(response(403, "nor here"));
    const auto spent = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(spent.has_value());
    CHECK(spent.error().body == "no");
    REQUIRE(spent.error().no_help.size() == 1);
    CHECK(spent.error().no_help[0].body == "nor here");
    CHECK(r.net.dead_calls > 0);
}

TEST_CASE("failover: a reload that leaves a chain alone leaves its fallbacks usable",
          "[app][provider][failover]") {
    FailoverRig r;
    const std::vector<config::Fallback> chain{
        {.ref = "openrouter/z-ai/glm-5.3", .then = {"openrouter/anthropic/claude-test"}}};
    auto hub = r.hub(chain);
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value()); // its route is made
    hub.reconfigure({config::Provider{.name = "openrouter",
                                      .profile = "",
                                      .url = std::string{kBase},
                                      .key = "k2"}}, // `dead` is gone
                    chain);
    r.router.script.emplace_back(response(403, "no"));
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->model == "anthropic/claude-test");
}

TEST_CASE("failover: a reload that moves a fallback during the call sends it to the new place",
          "[app][provider][failover]") {
    FailoverRig r;
    const std::vector<config::Fallback> chain{
        {.ref = "openrouter/z-ai/glm-5.3", .then = {"dead/z-ai/glm-5.3"}}};
    auto hub = r.hub(chain);
    r.router.script.emplace_back(response(403, "no"));
    r.router.script.emplace_back(response(403, "no"));
    r.router.on_stream = [&] { // while the first ref refuses, `dead` gets a URL that answers
        hub.reconfigure(
            {config::Provider{.name = "dead", .profile = "", .url = std::string{kBase}, .key = "k"},
             config::Provider{
                 .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k2"}},
            chain);
    };
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "dead");
    CHECK(r.net.dead_calls == 0); // the old URL is asked nothing
}

TEST_CASE("failover: a primary known to be out of quota is told once a run, until when",
          "[app][provider][failover]") {
    // Failure first: a call that skipped it said nothing, so the run went on with another model
    // and nobody knew.
    FailoverRig r;
    auto hub =
        r.hub({{.ref = "openrouter/z-ai/glm-5.3", .then = {"openrouter/anthropic/claude-test"}}});
    const auto runs_on = [&hub](std::string_view model) {
        const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
        REQUIRE(reply.has_value());
        CHECK(reply->model == model);
    };
    const auto line = [](std::string_view why) {
        return std::format("▶ failover: openrouter/z-ai/glm-5.3 → openrouter/anthropic/claude-test "
                           "({})",
                           why);
    };
    const auto until = [&r](provider::SystemTime at) {
        return "out of quota until " + app::until_text(at, r.clock.now());
    };
    const auto back = r.clock.now() + std::chrono::hours{2};
    r.gauge.mark_exhausted("openrouter", "z-ai/glm-5.3", back); // another agent's call found it
    std::vector<std::string> told{line(until(back))};
    runs_on("anthropic/claude-test");
    runs_on("anthropic/claude-test");
    CHECK(r.failovers() == told);

    // The next run is told again, once.
    hub.begin_run();
    told.push_back(told.front());
    runs_on("anthropic/claude-test");
    runs_on("anthropic/claude-test");
    CHECK(r.failovers() == told);

    // Its quota is back, then spent again: the call that finds out says so, and no other.
    r.clock.advance(std::chrono::hours{3});
    runs_on("z-ai/glm-5.3");
    r.router.script.emplace_back(response(429, "usage limit reached", {{"retry-after", "7200"}}));
    told.push_back(line("429"));
    runs_on("anthropic/claude-test");
    runs_on("anthropic/claude-test");
    CHECK(r.failovers() == told);

    // Out once more, found by a call that had begun to answer: the next one says it.
    r.clock.advance(std::chrono::hours{3});
    runs_on("z-ai/glm-5.3");
    const auto again = r.clock.now() + std::chrono::hours{1};
    r.gauge.mark_exhausted("openrouter", "z-ai/glm-5.3", again);
    told.push_back(line(until(again)));
    runs_on("anthropic/claude-test");
    CHECK(r.failovers() == told);
}

TEST_CASE("failover: a host that never answered hands the call to the next ref, and says so",
          "[app][provider][failover]") {
    FailoverRig r;
    auto hub = r.hub(kChain);
    CHECK(hub.chain("dead/z-ai/glm-5.3") ==
          std::vector<std::string>{"dead/z-ai/glm-5.3", "openrouter/z-ai/glm-5.3"});
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "openrouter");
    CHECK(r.failovers() ==
          std::vector<std::string>{"▶ failover: dead/z-ai/glm-5.3 → openrouter/z-ai/glm-5.3 "
                                   "(connection refused)"});
    REQUIRE(r.usage.records.size() == 1);
    CHECK(r.usage.records[0].provider == "openrouter");
    CHECK(r.usage.records[0].cost_usd.has_value()); // the fallback's own price

    // Asked again on the next call: it may be back.
    const auto dead_before = r.net.dead_calls;
    REQUIRE(ask(hub, "dead/z-ai/glm-5.3").has_value());
    CHECK(r.net.dead_calls > dead_before);
}

TEST_CASE("failover: that a host is not reached is told once an outage, not by every call",
          "[app][provider][failover]") {
    // Failure first: a task of six calls said it six times, and counted `6 failovers`.
    FailoverRig r;
    auto hub = r.hub(kChain);
    const auto runs_on = [&hub](std::string_view provider) {
        for (int call = 0; call < 3; ++call) {
            const auto reply = ask(hub, "dead/z-ai/glm-5.3");
            REQUIRE(reply.has_value());
            CHECK(reply->provider == provider);
        }
    };
    const std::string line = "▶ failover: dead/z-ai/glm-5.3 → openrouter/z-ai/glm-5.3 "
                             "(connection refused)";
    runs_on("openrouter");
    hub.begin_run(); // the outage is the same
    runs_on("openrouter");
    CHECK(r.failovers() == std::vector<std::string>{line});

    r.net.up = true;
    runs_on("dead");
    CHECK(r.failovers().size() == 1);

    // Another outage, in which it cannot even be connected once more: nothing is known of it.
    r.net.up = false;
    r.kv.put(provider::probe_cache_key("dead", kDead), "");
    REQUIRE(hub.set_fallbacks("dead/z-ai/glm-5.3",
                              {"openrouter/z-ai/glm-5.3", "openrouter/anthropic/claude-test"})
                .has_value());
    runs_on("openrouter");
    CHECK(r.failovers() == std::vector<std::string>{line, line});
}

TEST_CASE("failover: a run its fallback has carried waits out an outage of that fallback",
          "[app][provider][failover]") {
    // Failure first: the first ref never answered, so the outage of the one that did was taken
    // for a wrong URL, and the run ended.
    FailoverRig r;
    auto hub = r.hub(kChain);
    REQUIRE(ask(hub, "dead/z-ai/glm-5.3").has_value());
    for (int i = 0; i < 7; ++i) { // the first try, its four quick retries, and two of the next
        r.router.script.emplace_back(response(503, "busy"));
    }
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "openrouter");
}

TEST_CASE("failover: a run whose first key is not set waits for the fallback, and says so",
          "[app][provider][failover]") {
    // Failure first: it said that it waits for the model that has no key, and not that it has none.
    FailoverRig r;
    r.dead_key = "$NOT_SET";
    auto hub = r.hub(kChain);
    REQUIRE(ask(hub, "dead/z-ai/glm-5.3").has_value());
    for (int i = 0; i < 7; ++i) {
        r.router.script.emplace_back(response(503, "busy"));
    }
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "openrouter");
    CHECK(r.seen.events() ==
          std::vector<std::string>{
              "wait openrouter 503; dead/z-ai/glm-5.3: key $NOT_SET is not set, fix: export "
              "NOT_SET=… (a key that works), or: lol connect http://127.0.0.1:9/v1",
              "over openrouter 1"});
}

TEST_CASE("failover: a first key that is not set is told when the fallback breaks on the request",
          "[app][provider][failover]") {
    FailoverRig r;
    r.dead_key = "$NOT_SET";
    r.clock.cancel_from = 300;
    auto hub = r.hub(kChain);
    REQUIRE(ask(hub, "dead/z-ai/glm-5.3").has_value());
    r.router.by_request = breaks_on_poison(500);
    auto request = holding(kPoison);
    request.model = "dead/z-ai/glm-5.3";
    const auto reply = send(hub, request);
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().only_this);
    REQUIRE(reply.error().no_help.size() == 1);
    CHECK(reply.error().no_help.front().kind == provider::ErrorKind::unset);
}

TEST_CASE("failover: a run waits for its model while the fallback's key is refused",
          "[app][provider][failover]") {
    // Failure first: a night's outage ended on the second model's expired key.
    using std::chrono::minutes;
    const bool at_once = GENERATE(true, false); // or the network was gone first, for both
    CAPTURE(at_once);
    KeyRig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    (void)r.calls();
    const auto start = r.clock.now();
    r.net.by_request = [&](const net::Request& request) -> std::optional<net::Response> {
        const auto past = r.clock.now() - start;
        if (request.url.contains("main.example")) {
            return past < minutes{60} ? std::optional{response(503, "busy")} : std::nullopt;
        }
        return at_once || past > minutes{5} ? response(401, "expired") : response(503, "no way");
    };
    const auto reply = ask(hub, kKeyed);
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "main");
    CHECK(slept(r) >= minutes{60});
    CHECK(slept(r) <= minutes{66});
    const std::string both =
        "spare/z-ai/glm-5.3: key refused (401), fix: lol connect https://openrouter.ai/api/v1";
    const auto told = std::ranges::count_if(r.seen.notices,
                                            [&](const auto& line) { return line.contains(both); });
    if (at_once) {
        CHECK(r.seen.events() == std::vector<std::string>{"wait main 503; " + both, "over main 1"});
        CHECK(told == 0);
        CHECK(r.seen.notices.size() == 1); // ▶ failover, the first time
    } else {
        CHECK(r.seen.events() == std::vector<std::string>{"wait main 503", "over main 1"});
        CHECK(told == 1);
    }
}

TEST_CASE("failover: a fallback whose certificate is ruled out is named with what to do",
          "[app][provider][failover]") {
    // Failure first: the line said `refused (0)`.
    KeyRig r;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    r.net.by_request = [](const net::Request& request) {
        return request.url.contains("main.example") ? std::optional{response(503, "busy")}
                                                    : std::nullopt;
    };
    r.net.script.assign(
        9, net::Error{.code = net::Code::trust, .message = "denied", .fix = "allow it"});
    r.clock.cancel_from = 8;
    REQUIRE_FALSE(ask(hub, kKeyed).has_value());
    CHECK(r.seen.events() ==
          std::vector<std::string>{"wait main 503; spare/z-ai/glm-5.3: denied, fix: allow it",
                                   "over main 0"});
}

TEST_CASE("failover: a run that only its fallback can carry waits for that one, and says so",
          "[app][provider][failover]") {
    // Failure first: it said that it waits for the model whose key is refused.
    using std::chrono::minutes;
    KeyRig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    REQUIRE(ask(hub, "spare/z-ai/glm-5.3").has_value());
    const auto start = r.clock.now();
    r.net.by_request = [&](const net::Request& request) -> std::optional<net::Response> {
        if (request.url.contains("main.example")) {
            return response(401, "revoked");
        }
        return r.clock.now() - start < minutes{10} ? std::optional{response(503, "busy")}
                                                   : std::nullopt;
    };
    const auto reply = ask(hub, kKeyed);
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "spare");
    const auto events = r.seen.events();
    REQUIRE(events.size() == 2);
    CHECK(events[0].starts_with("wait spare 503; main/z-ai/glm-5.3: key refused (401), fix: "));
    CHECK(events[1] == "over spare 1");
}

TEST_CASE("failover: a wait goes over to the fallback once the first model is gone for good",
          "[app][provider][failover]") {
    // Failure first: the wait stayed that of the first model, so nobody saw the fallback come back.
    using std::chrono::minutes;
    KeyRig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    REQUIRE(ask(hub, "spare/z-ai/glm-5.3").has_value());
    const auto start = r.clock.now();
    r.net.by_request = [&](const net::Request& request) -> std::optional<net::Response> {
        const auto past = r.clock.now() - start;
        if (request.url.contains("main.example")) {
            return past < minutes{10} ? response(503, "busy") : response(401, "revoked");
        }
        return past < minutes{40} ? std::optional{response(503, "busy")} : std::nullopt;
    };
    const auto reply = ask(hub, kKeyed);
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "spare");
    const auto events = r.seen.events();
    REQUIRE(events.size() == 4);
    CHECK(events[0] == "wait main 503");
    CHECK(events[1] == "over main 0"); // nobody waits for it any more
    CHECK(events[2].starts_with("wait spare 503; main/z-ai/glm-5.3: key refused (401), fix: "));
    CHECK(events[3] == "over spare 1");
    CHECK(std::ranges::none_of(r.seen.notices,
                               [](const auto& line) { return line.contains("key refused"); }));
}

TEST_CASE("failover: a model that is waited for anew is asked anew whether it answers at all",
          "[app][provider][failover]") {
    // Failure first: the question of the wait before held for half an hour, though nobody waited.
    using std::chrono::minutes;
    KeyRig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    REQUIRE(ask(hub, "spare/z-ai/glm-5.3").has_value());
    const auto start = r.clock.now();
    std::vector<minutes> asked;
    r.net.by_request = [&](const net::Request& request) -> std::optional<net::Response> {
        const auto past = std::chrono::duration_cast<minutes>(r.clock.now() - start);
        const bool away = past >= minutes{5} && past < minutes{10};
        if (!request.url.contains("main.example")) {
            return away ? response(503, "busy") : response(401, "expired");
        }
        if (away) {
            return response(401, "revoked");
        }
        if (is_tiny(request)) {
            asked.push_back(past);
            return past < minutes{5} ? std::optional{response(503, "down")} : std::nullopt;
        }
        return response(500, "oops"); // it breaks on this one, each time
    };
    const auto reply = send(hub, holding("hello", kKeyed));
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().only_this);
    REQUIRE(asked.size() == 2);
    CHECK(asked[0] < minutes{5});
    CHECK(asked[1] < minutes{30}); // not half an hour after the first
}

TEST_CASE("failover: a fallback whose reply is cut off says nothing of the model that is down",
          "[app][provider][failover]") {
    // Failure first: `main answers again`, while it was down.
    using std::chrono::minutes;
    KeyRig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    const auto start = r.clock.now();
    r.net.by_request = [&](const net::Request& request) -> std::optional<net::Response> {
        const bool down =
            request.url.contains("main.example") || r.clock.now() - start < minutes{2};
        return down ? std::optional{response(503, "busy")} : std::nullopt;
    };
    r.net.script.emplace_back(cut_reply());
    const auto reply = ask(hub, kKeyed);
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "spare");
    CHECK(r.seen.events() == std::vector<std::string>{"wait main 503", "over main 0"});
}

TEST_CASE("failover: a model is not waited for any more as its fallback's reply begins",
          "[app][provider][failover]") {
    // Failure first: `waiting for main` stood there for the whole reply of the fallback.
    using std::chrono::minutes;
    KeyRig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    const auto start = r.clock.now();
    r.net.by_request = [&](const net::Request& request) -> std::optional<net::Response> {
        const bool down =
            request.url.contains("main.example") || r.clock.now() - start < minutes{2};
        return down ? std::optional{response(503, "busy")} : std::nullopt;
    };
    provider::Request request{.model = std::string{kKeyed}, .max_tokens = 10};
    ToldBySink sink{r.seen};
    const auto reply = run(hub.stream(request, sink));
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "spare");
    const std::vector<std::string> told{"wait main 503", "over main 0"}; // main is down still
    REQUIRE_FALSE(sink.at_output.empty());
    CHECK(sink.at_output.front() == told);
    CHECK(r.seen.events() == told);
}

TEST_CASE("failover: a fallback that never answered is not waited for because the first model did",
          "[app][provider][failover]") {
    // Failure first: a refused key and a wrong URL made a run that waited for ever.
    FailoverRig r;
    r.clock.cancel_from = 40;
    r.kv.put(provider::probe_cache_key("dead", kDead), // probed on an earlier day
             R"({"anthropic":false,"openai_chat":true,"openai_responses":false})");
    auto hub = r.hub({{.ref = "openrouter/z-ai/glm-5.3", .then = {"dead/z-ai/glm-5.3"}}});
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    r.router.by_request = [](const auto&) { return std::optional{response(401, "revoked")}; };
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().provider == "dead");
    CHECK(reply.error().message.starts_with("no reply yet from "));
    REQUIRE(reply.error().no_help.size() == 1);
    CHECK(reply.error().no_help[0].status == 401);
    CHECK(r.seen.events().empty());
}

TEST_CASE("failover: when neither can come back, the run ends at once with the first one's error",
          "[app][provider][failover]") {
    KeyRig r;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    r.net.by_request = [](const net::Request& request) {
        return std::optional{
            response(401, request.url.contains("main.example") ? "revoked" : "expired")};
    };
    const auto reply = ask(hub, kKeyed);
    REQUIRE_FALSE(reply.has_value());
    CHECK(provider::describe(reply.error()) ==
          "main/z-ai/glm-5.3: 401 — revoked; spare/z-ai/glm-5.3: 401 — expired");
    CHECK(r.clock.sleeps.empty());
    CHECK(r.seen.events().empty());
}

TEST_CASE("failover: a model that cannot even be connected is waited for, past a useless fallback",
          "[app][provider][failover]") {
    FailoverRig r;
    r.clock.cancel_from = 40; // it stays away
    auto hub = r.hub(kChain);
    hub.wait_from_start("dead"); // the resumed run had it
    r.router.by_request = [](const auto&) { return std::optional{response(401, "expired")}; };
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().kind == provider::ErrorKind::cancelled);
    REQUIRE_FALSE(r.seen.events().empty());
    CHECK(r.seen.events().front().starts_with("wait dead "));
    CHECK(r.seen.events().front().contains("openrouter/z-ai/glm-5.3: key refused (401)"));
    CHECK(r.failovers().size() == 1); // not at each round

    r.router.by_request = {}; // it has a new key
    r.clock.cancel_from = 1000;
    REQUIRE(ask(hub, "dead/z-ai/glm-5.3").has_value());
    CHECK(r.failovers().size() == 2);
}

TEST_CASE("failover: a request that its model breaks on is asked on, and the useless fallback told",
          "[app][provider][failover]") {
    KeyRig r;
    r.clock.cancel_from = 300;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    r.net.by_request = [](const net::Request& request) -> std::optional<net::Response> {
        if (!request.url.contains("main.example")) {
            return response(402, "pay");
        }
        return is_tiny(request) ? std::nullopt : std::optional{response(500, "oops")};
    };
    auto request = last_try(r.clock);
    request.model = kKeyed;
    const auto reply = send(hub, request);
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().only_this);
    CHECK(reply.error().provider == "main");
    CHECK(std::ranges::count_if(r.seen.notices, [](const auto& line) {
              return line.contains("spare/z-ai/glm-5.3: no credit (402), fix: ");
          }) == 1);
}

TEST_CASE("failover: no line about a useless fallback is longer than what the screen shows",
          "[app][provider][failover]") {
    KeyRig r;
    r.clock.cancel_from = 40;
    r.chain[0].then = {"spare/z-ai/glm-5.3", "spare/z-ai/glm-5.1", "spare/anthropic/claude-test"};
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    r.net.by_request = [](const net::Request& request) {
        return std::optional{request.url.contains("main.example") ? response(503, "busy")
                                                                  : response(401, "expired")};
    };
    REQUIRE_FALSE(ask(hub, kKeyed).has_value());
    auto lines = r.seen.events();
    std::ranges::copy(r.seen.notices, std::back_inserter(lines));
    for (const auto& model : r.chain[0].then) {
        CAPTURE(model);
        CHECK(std::ranges::count_if(lines, [&](const auto& line) {
                  return line.contains(model + ": key refused (401), fix: lol connect ");
              }) == 1);
    }
    for (const auto& line : lines) {
        CAPTURE(line);
        CHECK(agent::opening(line.starts_with("wait main ") ? line.substr(10) : line)
                  .ends_with(line.substr(line.size() - 5)));
    }
}

TEST_CASE("failover: a park names a fallback that is of no use, once",
          "[app][provider][failover]") {
    KeyRig r;
    auto hub = r.hub();
    REQUIRE(ask(hub, kKeyed).has_value());
    r.net.by_request = [](const net::Request& request) {
        return request.url.contains("main.example") ? std::nullopt
                                                    : std::optional{response(404, "unknown")};
    };
    for (int i = 0; i < 2; ++i) {
        r.gauge.mark_exhausted("main", "z-ai/glm-5.3", r.clock.now() + std::chrono::hours{2});
        const auto reply = ask(hub, kKeyed);
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "main");
    }
    CHECK(std::ranges::count_if(r.seen.notices, [](const auto& line) {
              return line.contains("spare/z-ai/glm-5.3: no such model (404), fix: ");
          }) == 2); // two parks, one after the other
}

TEST_CASE("failover: a gateway that cools down does not hold up a model that is back sooner",
          "[app][provider][failover]") {
    // Failure first: the time in the gateway's body outlasted the shorter one of the other's
    // header.
    FailoverRig r;
    auto hub =
        r.hub({{.ref = "openrouter/z-ai/glm-5.3", .then = {"openrouter/anthropic/claude-test"}}});
    r.router.script.emplace_back(cooling("240"));
    r.router.script.emplace_back(response(429, "slow down", {{"retry-after", "62"}}));
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->model == "anthropic/claude-test");
    CHECK(slept(r) == std::chrono::seconds{62});
}

TEST_CASE("failover: a host that answered before is retried, then the router fails over",
          "[app][provider][failover]") {
    FailoverRig r;
    // Probed on an earlier day: it spoke Chat then.
    r.kv.put(provider::probe_cache_key("dead", kDead),
             R"({"anthropic":false,"openai_chat":true,"openai_responses":false})");

    struct Counting final : provider::RouterListener {
        Usage& next;
        int switches = 0;

        explicit Counting(Usage& n) : next(n) {}

        void on_usage(const provider::UsageRecord& record) override { next.on_usage(record); }

        void on_park(const provider::Park& /*park*/) override {}

        void on_failover(const provider::Error& /*error*/,
                         const provider::Target& /*next*/) override {
            ++switches;
        }
    } counting{r.usage};

    auto hub = r.hub(kChain, "", &counting);
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "openrouter");
    CHECK(counting.switches == 1); // the ledger hears of it
    // The quick tries first, as on any outage: 1 s, 2 s, 4 s, 8 s.
    CHECK(r.clock.sleeps == std::vector<std::chrono::milliseconds>{std::chrono::seconds{1},
                                                                   std::chrono::seconds{2},
                                                                   std::chrono::seconds{4},
                                                                   std::chrono::seconds{8}});
    REQUIRE(r.failovers().size() == 1);
    CHECK(r.failovers().front().starts_with(
        "▶ failover: dead/z-ai/glm-5.3 → openrouter/z-ai/glm-5.3"));
}

TEST_CASE("failover: a fallback never crosses profiles, nor names an unknown provider",
          "[app][provider][failover]") {
    FailoverRig r;
    auto hub =
        r.hub({{.ref = "work.dead/z-ai/glm-5.3", .then = {"openrouter/z-ai/glm-5.3"}}}, "work");
    CHECK(hub.chain("work.dead/z-ai/glm-5.3").size() == 1);
    REQUIRE(hub.left_out().size() == 1); // for the start to say: nobody hears the observer yet
    CHECK(hub.left_out().front().contains("never crosses profiles"));
    CHECK(r.seen.notices.empty());

    const auto unknown = hub.set_fallbacks("openrouter/z-ai/glm-5.3", {"nowhere/x"});
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().message.contains("nowhere/x"));
    CHECK(r.router.requests.empty()); // refused as it is set: no list, no key and no call needed
    CHECK(r.net.dead_calls == 0);
    // Words replace a list; none clears it.
    REQUIRE(hub.set_fallbacks("openrouter/z-ai/glm-5.3", {"openrouter/anthropic/claude-test"})
                .has_value());
    CHECK(hub.chain("openrouter/z-ai/glm-5.3").size() == 2);
    REQUIRE(hub.set_fallbacks("openrouter/z-ai/glm-5.3", {}).has_value());
    CHECK(hub.chain("openrouter/z-ai/glm-5.3").size() == 1);
}

TEST_CASE("failover: a [fallback] row may leave out the env. of a provider of the environment",
          "[app][provider][failover]") {
    // Failure first: the guide's own `zai/glm-5.1` was left out where both keys are variables.
    FailoverRig r;
    auto hub = r.hub({});
    const auto at = [](std::string name, std::string profile) {
        return config::Provider{.name = std::move(name),
                                .profile = std::move(profile),
                                .url = std::string{kBase},
                                .key = "k"};
    };
    const std::vector<config::Fallback> row{
        {.ref = "zai/glm-5.1", .then = {"openrouter/z-ai/glm-5.1:nitro"}}};
    hub.reconfigure({at("env.zai", "env"), at("env.openrouter", "env")}, row);
    CHECK(hub.chain("env.zai/glm-5.1") ==
          std::vector<std::string>{"env.zai/glm-5.1", "env.openrouter/z-ai/glm-5.1:nitro"});
    CHECK(r.seen.notices.empty());

    // One of that name in the config is the one that is meant, as with -m.
    hub.reconfigure({at("zai", ""), at("env.zai", "env"), at("openrouter", "")}, row);
    CHECK(hub.chain("zai/glm-5.1").size() == 2);
    CHECK(hub.chain("env.zai/glm-5.1").size() == 1);

    // Nothing looser than that: a wrong name and another profile's stay out, and are said.
    hub.reconfigure({at("env.openrouter", "env"), at("work.zai", "work")},
                    {{.ref = "zai/glm-5.1", .then = {"openrouter/z-ai/glm-5.1"}},
                     {.ref = "openrouter/gpt-6", .then = {"openai/gpt-6"}}});
    CHECK(hub.chain("work.zai/glm-5.1").size() == 1);
    CHECK(hub.chain("env.openrouter/gpt-6").size() == 1);
    REQUIRE(r.seen.notices.size() == 2);
    CHECK(r.seen.notices[0].contains("zai/glm-5.1 is no <provider>/<model>"));
    CHECK(r.seen.notices[1].contains("openai/gpt-6 is no <provider>/<model>"));
}

TEST_CASE("failover: the words split into a model and the ones that stand in for it",
          "[app][provider][failover]") {
    CHECK(app::split_chain("opus") == std::vector<std::string_view>{"opus"});
    CHECK(app::split_chain("glm 5.1 from z.ai") ==
          std::vector<std::string_view>{"glm 5.1 from z.ai"});
    CHECK(app::split_chain("glm 5.1, then openrouter/z-ai/glm-5.1 then kimi") ==
          std::vector<std::string_view>{"glm 5.1", "openrouter/z-ai/glm-5.1", "kimi"});
    CHECK(app::split_chain(" a ,  then  b ") == std::vector<std::string_view>{"a", "b"});
    CHECK(app::split_chain("").empty());
}

TEST_CASE("reasoning: by the model's tier and the agent's role", "[app][provider][reasoning]") {
    using app::Tier;
    using R = provider::Reasoning;
    // Smart: little thinking, more where a judgment is the work.
    CHECK(app::effort_for("main", Tier::smart) == R::low);
    CHECK(app::effort_for("worker:2", Tier::smart) == R::low);
    CHECK(app::effort_for("", Tier::smart) == R::low);
    CHECK(app::effort_for("judge", Tier::smart) == R::medium);
    CHECK(app::effort_for("plan:docs/plans", Tier::smart) == R::medium);
    CHECK(app::effort_for("review:src/net", Tier::smart) == R::medium);
    // Cheap: one level more, it needs the thinking to be good.
    CHECK(app::effort_for("main", Tier::cheap) == R::medium);
    CHECK(app::effort_for("worker:2", Tier::cheap) == R::medium);
    CHECK(app::effort_for("judge", Tier::cheap) == R::high);
    CHECK(app::effort_for("plan", Tier::cheap) == R::high);
    CHECK(app::effort_for("review:src/net", Tier::cheap) == R::high);
    // The tier from the catalog's prices; an unknown one is smart.
    CHECK(app::tier_of(std::nullopt) == Tier::smart);
    CHECK(app::tier_of(provider::Pricing{.in = 0.07, .out = 1.4}) == Tier::cheap);
    CHECK(app::tier_of(provider::Pricing{.in = app::kCheapInputUsdPerMtok, .out = 5}) ==
          Tier::smart);
    CHECK(app::tier_of(provider::Pricing{.in = 3, .out = 15}) == Tier::smart);
    // Failure first: a low input price alone had Kimi K3 think much, at $15.90 per million tokens.
    CHECK(app::tier_of(provider::Pricing{.in = 0.19, .out = 15.9}) == Tier::smart);
    CHECK(app::tier_of(provider::Pricing{.in = 0.75, .out = 4.5}) == Tier::cheap);

    Rig r;
    auto hub = r.hub(false);
    const auto sent_reasoning = [&](std::string model,
                                    std::string agent,
                                    std::optional<provider::Reasoning> chosen = std::nullopt) {
        provider::Request request;
        request.model = std::move(model);
        request.agent = std::move(agent);
        if (chosen) {
            request.reasoning = *chosen;
            request.reasoning_chosen = true;
        }
        RecordingSink sink;
        REQUIRE(run(hub.stream(request, sink)).has_value());
        const auto body = boost::json::parse(r.net.requests.back().body).as_object();
        const auto* reasoning = body.if_contains("reasoning");
        return reasoning != nullptr ? std::string{reasoning->at("effort").as_string()}
                                    : std::string{};
    };
    // The list says glm-5.3 takes "reasoning" at $0.07 per million input tokens: cheap.
    CHECK(sent_reasoning("openrouter/z-ai/glm-5.3", "main") == "medium");
    CHECK(sent_reasoning("openrouter/z-ai/glm-5.3", "judge") == "high");
    CHECK(sent_reasoning("openrouter/z-ai/glm-5.3:free", "judge").empty());
    // A spawner's choice always wins, off included: said, since left out it would think anyway.
    CHECK(sent_reasoning("openrouter/z-ai/glm-5.3", "worker:1", provider::Reasoning::low) == "low");
    // To this one as its least level: it cannot stop. OpenRouter's list has it `"mandatory": true`,
    // for whichever host serves it, and its docs say not to send such a model `none`, as the model
    // rejects it (Reasoning tokens § Discovering per-model reasoning options, 2027-01-02).
    CHECK(sent_reasoning("openrouter/z-ai/glm-5.3", "judge", provider::Reasoning::off) == "low");

    // `/effort`: main and the workers think that much, from the next request on.
    const std::string glm = "openrouter/z-ai/glm-5.3";
    hub.set_effort(R::high);
    CHECK(sent_reasoning(glm, "main") == "high");
    CHECK(sent_reasoning(glm, "worker:1") == "high");
    CHECK(sent_reasoning(glm + ":free", "main").empty()); // it cannot think
    CHECK(sent_reasoning(glm, "worker:1", R::low) == "low");
    hub.set_effort(R::off);
    CHECK(sent_reasoning(glm, "main") == "low");   // mandatory, as above
    CHECK(sent_reasoning(glm, "judge") == "high"); // a judge keeps at least its own
    CHECK(sent_reasoning(glm, "review:src/net") == "high");
    // Over high: for main and the workers alone, and only as far as the model goes.
    hub.set_effort(R::max);
    CHECK(hub.effort_of("main", {.provider = "openrouter", .model = "z-ai/glm-5.3"}) == R::max);
    CHECK(hub.effort_of("judge", {.provider = "openrouter", .model = "z-ai/glm-5.3"}) == R::high);
    CHECK(sent_reasoning(glm, "main") == "high"); // its list names no level
    hub.set_effort(std::nullopt);
    CHECK(sent_reasoning(glm, "main") == "medium");

    const app::ModelRef ref{.provider = "openrouter", .model = "z-ai/glm-5.3"};
    CHECK(hub.thinks(ref) == true);
    CHECK(hub.thinks({.provider = "openrouter", .model = "z-ai/glm-5.3:free"}) == false);
    CHECK_FALSE(hub.thinks({.provider = "openrouter", .model = "never/listed"}).has_value());
}

TEST_CASE("failover: words set from one thread while agents read their chains on others",
          "[app][provider][failover][concurrency]") {
    FailoverRig r;
    auto hub = r.hub(kChain);
    constexpr int kRounds = 2000;
    std::atomic<int> wrong{0}; // Catch2 assertions are for the test's own thread
    std::thread writer([&] {
        for (int i = 0; i < kRounds; ++i) {
            const auto set =
                i % 2 == 0 ? hub.set_fallbacks("dead/z-ai/glm-5.3", {})
                           : hub.set_fallbacks("dead/z-ai/glm-5.3", {"openrouter/z-ai/glm-5.3"});
            if (!set) {
                ++wrong;
            }
        }
    });
    std::vector<std::thread> readers;
    for (int t = 0; t < 3; ++t) {
        readers.emplace_back([&] {
            for (int i = 0; i < kRounds; ++i) {
                const auto chain = hub.chain("dead/z-ai/glm-5.3");
                // Whole or empty, never half a list.
                if (chain.size() != 1 &&
                    (chain.size() != 2 || chain[1] != "openrouter/z-ai/glm-5.3")) {
                    ++wrong;
                }
            }
        });
    }
    writer.join();
    for (auto& reader : readers) {
        reader.join();
    }
    CHECK(wrong == 0);
}

TEST_CASE("failover: under --max-cost a fallback without a price stands in for nothing",
          "[app][provider][failover]") {
    Rig r;
    auto hub = r.hub(true);
    REQUIRE(
        hub.set_fallbacks("openrouter/z-ai/glm-5.3", {"openrouter/z-ai/glm-unlisted"}).has_value());
    for (int i = 0; i < 5; ++i) { // the first try and its four quick retries
        r.net.script.emplace_back(response(503, "busy"));
    }
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().status == 503);
    for (const auto& sent : r.net.requests) {
        CHECK_FALSE(sent.body.contains("glm-unlisted")); // the cap could not have counted it
    }
}

TEST_CASE("failover: --max-cost learns a fallback's price as it is needed, and uses none without",
          "[app][provider][failover]") {
    // `alt` answers like the router; its list has been read by nobody before the switch.
    Rig r;
    constexpr std::string_view kAlt = "https://alt.example/api/v1";
    const lol::test::TempDir dir;
    REQUIRE(app::log::open(dir.path(), config::Scrubber{std::vector<std::string>{"k-unused"}}));
    app::ModelHub hub{
        {config::Provider{
             .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k1"},
         config::Provider{.name = "alt", .profile = "", .url = std::string{kAlt}, .key = "k2"}},
        r.keys,
        app::HubDeps{.transport = r.net,
                     .cache = r.kv,
                     .clock = r.clock,
                     .gauge = r.gauge,
                     .catalog = r.catalog,
                     .listener = &r.usage,
                     .priced_only = true,
                     .observer = &r.seen,
                     .fallbacks = {{.ref = "openrouter/z-ai/glm-5.3",
                                    .then = {"alt/z-ai/glm-unlisted", "alt/z-ai/glm-5.3"}}},
                     .roll = [] { return 0.0; }}};
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    CHECK(std::ranges::none_of(r.net.requests,
                               [](const auto& q) { return q.url.contains("alt.example"); }));

    r.net.script.emplace_back(response(403, "no"));
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    app::log::close();
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "alt");
    CHECK(reply->model == "z-ai/glm-5.3");
    REQUIRE(r.usage.records.size() == 2);
    CHECK(r.usage.records[1].ceiling_usd.has_value()); // the cap counts it
    for (const auto& sent : r.net.requests) {
        CHECK_FALSE(sent.body.contains("glm-unlisted"));
    }
    const auto logged = read_file(dir / "lol.log");
    CHECK(logged.contains("alt/z-ai/glm-unlisted left out of this call"));
    CHECK(logged.contains("--max-cost"));
    REQUIRE(r.seen.notices.size() == 1);
    CHECK(r.seen.notices[0] == "▶ failover: openrouter/z-ai/glm-5.3 → alt/z-ai/glm-5.3 (403)");
}

TEST_CASE("failover: under --max-cost a dead first ref hands over to a fallback with a price",
          "[app][provider][failover]") {
    FailoverRig r;
    r.priced_only = true;
    auto hub = r.hub(kChain);
    const auto reply = ask(hub, "dead/z-ai/glm-5.3");
    REQUIRE(reply.has_value()); // before: the first ref's list was asked for, and that ended it
    CHECK(reply->provider == "openrouter");
    CHECK(r.failovers().size() == 1);
}

TEST_CASE("failover: under --max-cost a list that hangs is given up once, and the chain goes on",
          "[app][provider][failover]") {
    // Failure first: the price was asked for without a limit, and of the first ref twice, before
    // any fallback was tried.
    FailoverRig r;
    r.priced_only = true;
    r.list_wait = std::chrono::milliseconds{50};
    r.net.hangs = true;
    SECTION("the first ref's") {
        auto hub = r.hub(kChain);
        const auto reply = ask(hub, "dead/z-ai/glm-5.3");
        REQUIRE(reply.has_value());
        CHECK(reply->provider == "openrouter");
        CHECK(r.failovers() ==
              std::vector<std::string>{"▶ failover: dead/z-ai/glm-5.3 → openrouter/z-ai/glm-5.3 "
                                       "(no model list within 0.05 s)"});
    }
    SECTION("a fallback's") {
        auto hub = r.hub({{.ref = "openrouter/z-ai/glm-5.3",
                           .then = {"dead/z-ai/glm-5.3", "openrouter/anthropic/claude-test"}}});
        r.router.script.emplace_back(response(403, "no"));
        const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
        REQUIRE(reply.has_value());
        CHECK(reply->model == "anthropic/claude-test");
        CHECK(r.failovers().size() == 1);
    }
    CHECK_FALSE(r.net.waited_out);
    CHECK(r.net.dead_calls == 1);
}

TEST_CASE("failover: under --max-cost a slow list is waited for when no other model can answer",
          "[app][provider][failover]") {
    // Failure first: a first run on a slow line ended with "no model list within 5 s".
    FailoverRig r;
    r.priced_only = true;
    r.list_wait = std::chrono::milliseconds{1};
    r.router.slow = std::chrono::milliseconds{60};
    auto hub = r.hub({});
    const auto reply = ask(hub, "openrouter/z-ai/glm-5.3");
    REQUIRE(reply.has_value());
    CHECK(reply->provider == "openrouter");
}

TEST_CASE("failover: a fallback nothing is known of is not asked for reasoning",
          "[app][provider][failover][reasoning]") {
    Rig r;
    r.kv.put(provider::probe_cache_key("alt", "https://alt.example/api/v1"),
             R"({"anthropic":false,"openai_chat":true,"openai_responses":false})");
    app::ModelHub hub{
        {config::Provider{
             .name = "openrouter", .profile = "", .url = std::string{kBase}, .key = "k1"},
         config::Provider{
             .name = "alt", .profile = "", .url = "https://alt.example/api/v1", .key = "k2"}},
        r.keys,
        app::HubDeps{
            .transport = r.net,
            .cache = r.kv,
            .clock = r.clock,
            .gauge = r.gauge,
            .catalog = r.catalog,
            .listener = &r.usage,
            .fallbacks = {{.ref = "openrouter/z-ai/glm-5.3", .then = {"alt/z-ai/glm-5.3"}}}}};
    r.net.script.emplace_back(response(403, "no"));
    r.net.on_stream = [&r] { r.net.lists = false; }; // alt's list cannot be read when it is needed
    REQUIRE(ask(hub, "openrouter/z-ai/glm-5.3").has_value());
    REQUIRE(r.usage.records.size() == 1);
    CHECK(r.usage.records[0].provider == "alt");
    CHECK_FALSE(r.usage.records[0].cost_usd.has_value()); // unknown, never $0
    const auto& sent = r.net.requests.back();
    REQUIRE(sent.url.contains("alt.example"));
    CHECK_FALSE(boost::json::parse(sent.body).as_object().contains("reasoning"));
}

TEST_CASE("failover: a then b, each asked for reasoning only if it can reason",
          "[app][provider][failover][reasoning]") {
    // glm-5.3's list entry takes "reasoning"; glm-5.3:free's does not. Both speak Chat.
    const auto run_chain = [](std::string first, std::string then) {
        Rig r;
        auto hub = r.hub(false);
        REQUIRE(hub.set_fallbacks(first, {then}).has_value());
        for (int i = 0; i < 5; ++i) { // the first try and its four quick retries
            r.net.script.emplace_back(response(503, "busy"));
        }
        provider::Request request;
        request.model = first;
        request.agent = "judge";
        RecordingSink sink;
        REQUIRE(run(hub.stream(request, sink)).has_value());
        std::vector<bool> asked; // per streamed request, in order
        for (const auto& sent : r.net.requests) {
            if (sent.method != net::Method::post || sent.body.contains("\"max_tokens\":1,")) {
                continue; // the probe's one-token request
            }
            const auto body = boost::json::parse(sent.body).as_object();
            asked.push_back(body.contains("reasoning") || body.contains("thinking"));
        }
        return asked;
    };
    const auto glm_first = run_chain("openrouter/z-ai/glm-5.3", "openrouter/z-ai/glm-5.3:free");
    REQUIRE(glm_first.size() == 6);
    CHECK(glm_first.front());
    CHECK_FALSE(glm_first.back()); // before: high reasoning sent to :free too

    const auto claude_first = run_chain("openrouter/z-ai/glm-5.3:free", "openrouter/z-ai/glm-5.3");
    REQUIRE(claude_first.size() == 6);
    CHECK_FALSE(claude_first.front());
    CHECK(claude_first.back()); // before: the fallback lost the reasoning it can do
}

TEST_CASE("failover: the words resolve to a chain that changes nothing until it is used",
          "[app][provider][failover]") {
    FailoverRig r;
    auto hub = r.hub({});
    app::LiveScrubber scrubber;
    boost::asio::io_context io;
    boost::asio::thread_pool blocking{1};
    app::Models models{app::ModelsDeps{.hub = hub,
                                       .catalog = r.catalog,
                                       .scrubber = scrubber,
                                       .io = io,
                                       .blocking = blocking.get_executor(),
                                       .main_model = [] { return std::string{}; }}};
    const app::ModelListing listing{
        .providers = {{.name = "openrouter",
                       .profile = "",
                       .url = std::string{kBase},
                       .models = {{.id = "z-ai/glm-5.3", .created = 0},
                                  {.id = "anthropic/claude-test", .created = 0}}}},
        .failed = {},
        .without_list = {"dead"}};

    const auto chain = models.match_chain("dead/z-ai/glm-5.3, then claude test", listing);
    REQUIRE(chain.has_value());
    CHECK(*chain ==
          std::vector<std::string>{"dead/z-ai/glm-5.3", "openrouter/anthropic/claude-test"});
    // Before: matching already set the fallbacks, even when the switch then failed.
    CHECK(hub.chain("dead/z-ai/glm-5.3").size() == 1);
    REQUIRE(models.use_chain(*chain).has_value());
    CHECK(hub.chain("dead/z-ai/glm-5.3") == *chain);
    // One name leaves the list as it is.
    REQUIRE(models.use_chain(std::vector<std::string>{"dead/z-ai/glm-5.3"}).has_value());
    CHECK(hub.chain("dead/z-ai/glm-5.3").size() == 2);

    CHECK_FALSE(models.match_chain("nothing-like-it, then claude test", listing).has_value());
    blocking.join();
}

TEST_CASE("models: which host is said in words, beside `then`, `from` and a full ref",
          "[app][provider][failover]") {
    FailoverRig r;
    auto hub = r.hub({});
    app::LiveScrubber scrubber;
    boost::asio::io_context io;
    boost::asio::thread_pool blocking{1};
    app::Models models{app::ModelsDeps{.hub = hub,
                                       .catalog = r.catalog,
                                       .scrubber = scrubber,
                                       .io = io,
                                       .blocking = blocking.get_executor(),
                                       .main_model = [] { return std::string{}; }}};
    const app::ModelListing listing{
        .providers = {{.name = "openrouter",
                       .profile = "",
                       .url = std::string{kBase},
                       .models = {{.id = "z-ai/glm-5.3", .created = 0},
                                  {.id = "anthropic/claude-test", .created = 0}}},
                      {.name = "zai",
                       .profile = "",
                       .url = "https://api.z.ai/v4",
                       .models = {{.id = "glm-5.9", .created = 0}}}},
        .failed = {},
        .without_list = {"dead"}};
    const auto refs = [&](std::string_view text) {
        return models.match_chain(text, listing).value_or(std::vector<std::string>{"none"});
    };
    // Neither is guessed away: the word is OpenRouter's, and what it was said of is not.
    const auto other = models.match("glm 5.9, fastest", listing);
    REQUIRE_FALSE(other.has_value());
    CHECK(other.error().message ==
          "\"fastest\" says which of OpenRouter's hosts answers, and this is zai/glm-5.9");
    CHECK(other.error().fix.contains("from openrouter"));
    CHECK_FALSE(models.match("dead/glm fastest", listing).has_value()); // it has no list to check

    CHECK(refs("glm 5.3, fastest, then claude test, cheapest") ==
          std::vector<std::string>{"openrouter/z-ai/glm-5.3:nitro",
                                   "openrouter/anthropic/claude-test:floor"});
    CHECK(refs("glm from openrouter, cheapest") ==
          std::vector<std::string>{"openrouter/z-ai/glm-5.3:floor"});
    CHECK(refs("openrouter/z-ai/glm-5.3 fastest") ==
          std::vector<std::string>{"openrouter/z-ai/glm-5.3:nitro"});
    CHECK(refs("openrouter/z-ai/glm-5.3:nitro") ==
          std::vector<std::string>{"openrouter/z-ai/glm-5.3:nitro"});

    // What an agent names: a full ref needs no list.
    const auto& agents = models.resolver();
    CHECK(agents.resolve("openrouter/z-ai/glm-5.3, fastest") == "openrouter/z-ai/glm-5.3:nitro");
    CHECK(agents.resolve("openrouter/z-ai/glm-5.3:floor") == "openrouter/z-ai/glm-5.3:floor");
    CHECK_FALSE(agents.resolve("dead/z-ai/glm-5.3, fastest").has_value());
    blocking.join();
}
