// Retry before the first byte, failover inside one profile, parking when out of fuel, usage.

#include "lol/provider/quirks.hpp"
#include "lol/provider/router.hpp"

#include "support/provider_fakes.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cstddef>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <numeric>
#include <optional>
#include <utility>

using namespace lol::provider;
using namespace lol::provider::testing;
using std::chrono::milliseconds;
using std::chrono::seconds;

namespace {

class RecordingListener final : public RouterListener {
public:
    std::vector<UsageRecord> usage;
    std::vector<SystemTime> parks;
    Park parked;                        // the last one
    std::vector<std::string> failovers; // "<status> → <next provider>"
    std::vector<std::string> skips;     // "<model not asked> → <model asked>"
    std::vector<std::string> again;     // why the same one is asked once more
    std::vector<std::string> answers;   // who answered, by model

    void on_usage(const UsageRecord& record) override { usage.push_back(record); }

    void on_park(const Park& park) override {
        parks.push_back(park.until);
        parked = park;
    }

    void on_failover(const Error& error, const Target& next) override {
        failovers.push_back(std::to_string(error.status) + " → " + next.provider->name());
    }

    void on_skip(const Target& spent,
                 SystemTime /*until*/,
                 const Target& next,
                 const Error* silent) override {
        skips.push_back(spent.model + " → " + next.model +
                        (silent != nullptr ? ": " + in_brief(*silent) : ""));
    }

    void on_ask_again(const Error& error) override { again.push_back(in_brief(error)); }

    void on_answer(const Target& target) override { answers.push_back(target.model); }
};

Endpoint endpoint(std::string name, std::string profile = "", Dialect d = Dialect::openai_chat) {
    return Endpoint{.name = std::move(name),
                    .profile = std::move(profile),
                    .base_url = "https://llm.example.test/v1",
                    .key = "k",
                    .dialect = d};
}

Request hello() {
    return Request{.model = "ignored", .messages = {Message{.parts = {Text{"hi"}}}}};
}

lol::net::Response status(unsigned code) {
    return response(code, "busy");
}

struct World {
    FakeTransport transport;
    FakeClock clock;
    FuelGauge gauge;
    RecordingListener listener;
    Provider first{endpoint("zai"), {.transport = transport}};
    Provider second{endpoint("openrouter"), {.transport = transport}};

    Router router(std::vector<Target> targets, const Catalog* catalog = nullptr) {
        auto r = Router::create(
            std::move(targets),
            {.clock = clock, .gauge = gauge, .catalog = catalog, .listener = &listener});
        REQUIRE(r.has_value());
        return std::move(*r);
    }
};

// Time stands still: a sleep ends by an Esc alone.
class StandingClock final : public Clock {
public:
    std::function<void()> on_sleep; // as each one starts

    [[nodiscard]] SystemTime now() const override {
        return must(parse_rfc3339("2026-12-14T12:00:00Z"));
    }

    boost::asio::awaitable<bool> sleep_for(milliseconds /*duration*/) override {
        boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor,
                                        std::chrono::hours{1});
        boost::asio::post(timer.get_executor(), [this] { on_sleep(); });
        boost::system::error_code ec;
        co_await timer.async_wait(boost::asio::redirect_error(boost::asio::use_awaitable, ec));
        co_return !ec;
    }
};

} // namespace

TEST_CASE("router: create refuses an empty list, a null provider and mixed profiles",
          "[provider][router]") {
    FakeTransport transport;
    FakeClock clock;
    FuelGauge gauge;
    Provider work(endpoint("mar", "work"), {.transport = transport});
    Provider personal(endpoint("zai", "personal"), {.transport = transport});

    CHECK(Router::create({}, {.clock = clock, .gauge = gauge}).error().kind == ErrorKind::config);
    CHECK_FALSE(Router::create({{nullptr, "m"}}, {.clock = clock, .gauge = gauge}).has_value());
    CHECK_FALSE(Router::create({{&work, ""}}, {.clock = clock, .gauge = gauge}).has_value());
    const auto mixed =
        Router::create({{&work, "a"}, {&personal, "b"}}, {.clock = clock, .gauge = gauge});
    REQUIRE_FALSE(mixed.has_value());
    CHECK(mixed.error().message.find("never crosses profiles") != std::string::npos);
}

TEST_CASE("router: output already started → no retry, no failover, the error surfaces",
          "[provider][router]") {
    World w;
    w.transport.push_fixture("vllm/truncated.sse");
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::truncated);
    CHECK(r.error().output_started);
    CHECK(w.transport.requests.size() == 1);
    CHECK(w.clock.sleeps.empty());
    CHECK(w.listener.failovers.empty());
}

TEST_CASE("router: a 400 is returned without retry or failover", "[provider][router]") {
    World w;
    w.transport.push_fixture("router/400-context.http");
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 400);
    CHECK(w.transport.requests.size() == 1);
}

TEST_CASE("router: every target fails → the last error", "[provider][router]") {
    World w;
    for (int i = 0; i < 10; ++i) {
        w.transport.push(status(503));
    }
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 503);
    CHECK(r.error().provider == "openrouter");
    CHECK(w.transport.requests.size() == 10);
    CHECK(w.transport.pending() == 0);
}

TEST_CASE("router: first model 429 ×5 → backoff 1,2,4,8 s → second model answers",
          "[provider][router]") {
    World w;
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(429));
    }
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{&w.first, "glm-a"}, {&w.second, "glm-b"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(text_of(*r) == "Hello from lol.");
    CHECK(r->provider == "openrouter");
    CHECK(r->model == "glm-b");
    CHECK(w.clock.sleeps ==
          std::vector<milliseconds>{seconds{1}, seconds{2}, seconds{4}, seconds{8}});
    REQUIRE(w.transport.requests.size() == 6);
    CHECK(w.transport.requests[0].body.find("\"glm-a\"") != std::string::npos);
    CHECK(w.transport.requests[5].body.find("\"glm-b\"") != std::string::npos);
    CHECK(w.listener.failovers == std::vector<std::string>{"429 → openrouter"});
    REQUIRE(w.listener.usage.size() == 1);
    CHECK(w.listener.usage[0].provider == "openrouter");
    CHECK(w.listener.usage[0].usage == Usage{.in = 12, .out = 5, .cache_read = 100});
    CHECK_FALSE(w.listener.usage[0].cost_usd.has_value()); // no price known: blank, not $0
}

TEST_CASE("router: retry-after replaces the backoff step", "[provider][router]") {
    World w;
    w.transport.push_fixture("openrouter/429.http"); // retry-after: 2
    w.transport.push(net_error(lol::net::Code::connect, "reset"));
    w.transport.push_fixture("zai/text.sse");
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    CHECK(w.clock.sleeps == std::vector<milliseconds>{seconds{2}, seconds{2}});
}

TEST_CASE("router: a usage limit parks until the reset, then resumes", "[provider][router]") {
    World w;
    w.transport.push_fixture("router/429-usage-limit.http"); // resetAt 13:00, clock at 12:00
    w.transport.push_fixture("zai/text.sse");
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    const auto reset = must(parse_rfc3339("2026-12-14T13:00:00Z"));
    CHECK(w.listener.parks == std::vector<SystemTime>{reset});
    CHECK(std::ranges::fold_left(w.clock.sleeps, milliseconds{0}, std::plus{}) ==
          std::chrono::hours{1});
    CHECK(w.transport.requests.size() == 2); // no retries burned on the limit
}

TEST_CASE("router: a park ends when the user wants the model asked again, and a new refusal's time "
          "counts",
          "[provider][router]") {
    // They had topped up two seconds after the 429, and lol would not ask for an hour.
    World w;
    StandingClock clock;
    auto router = Router::create({{&w.first, "glm"}},
                                 {.clock = clock, .gauge = w.gauge, .listener = &w.listener});
    REQUIRE(router.has_value());
    w.transport.push_fixture("router/429-usage-limit.http"); // resetAt 13:00
    const auto first = must(parse_rfc3339("2026-12-14T13:00:00Z"));
    const auto later = must(parse_rfc3339("2026-12-14T14:00:00Z"));
    int lines = 0;
    clock.on_sleep = [&] {
        CHECK(w.transport.requests.size() == static_cast<std::size_t>(lines) + 1);
        if (++lines == 1) {
            w.transport.push(response(429,
                                      R"({"error":{"message":"limit reached",)"
                                      R"("resetAt":"2026-12-14T14:00:00Z"}})"));
        } else {
            CHECK(w.gauge.exhausted_until("zai", "glm", clock.now()) == later);
            w.transport.push_fixture("zai/text.sse");
        }
        w.gauge.ask_again();
    };
    RecordingSink sink;
    REQUIRE(run(router->stream(hello(), sink)).has_value());
    CHECK(w.transport.requests.size() == 3);
    CHECK(w.listener.parks == std::vector<SystemTime>{first, later});
}

TEST_CASE("router: one answer to the user's line goes for every agent on the model",
          "[provider][router]") {
    // A hive on one model: whoever wakes after the first was refused anew has its answer, and
    // sixteen questions would get the same one.
    constexpr std::size_t kAgents = 16;
    World w;
    StandingClock clock;
    w.transport.push_fixture("router/429-usage-limit.http"); // resetAt 13:00
    std::size_t waits = 0;
    clock.on_sleep = [&] {
        if (++waits % kAgents != 0) {
            return;
        }
        CHECK(w.transport.requests.size() == waits / kAgents); // of all of them together
        if (waits == kAgents) {
            w.transport.push(response(429,
                                      R"({"error":{"message":"limit reached",)"
                                      R"("resetAt":"2026-12-14T14:00:00Z"}})"));
        } else {
            for (std::size_t agent = 0; agent < kAgents; ++agent) {
                w.transport.push_fixture("zai/text.sse");
            }
        }
        w.gauge.ask_again();
    };
    boost::asio::io_context io;
    std::deque<Router> routers; // one an agent, as a session has them, and one gauge
    std::deque<RecordingSink> sinks;
    std::size_t answered = 0;
    for (std::size_t agent = 0; agent < kAgents; ++agent) {
        auto router = Router::create({{&w.first, "glm"}},
                                     {.clock = clock, .gauge = w.gauge, .listener = &w.listener});
        REQUIRE(router.has_value());
        routers.push_back(std::move(*router));
        boost::asio::co_spawn(
            io,
            routers.back().stream(hello(), sinks.emplace_back()),
            [&](const std::exception_ptr& failed, const std::expected<Message, Error>& reply) {
                CHECK_FALSE(failed);
                answered += reply.has_value() ? std::size_t{1} : 0;
            });
    }
    io.run();
    CHECK(answered == kAgents);
    CHECK(w.transport.requests.size() == 2 + kAgents);
    std::vector<SystemTime> parks(kAgents, must(parse_rfc3339("2026-12-14T13:00:00Z")));
    parks.insert(parks.end(), kAgents, must(parse_rfc3339("2026-12-14T14:00:00Z")));
    CHECK(w.listener.parks == parks);
}

TEST_CASE("router: a refusal of what was asked before the user's line is no answer to it",
          "[provider][router]") {
    // They top up and type while a request is under way: its 429 is of the time before, and lol
    // would wait an hour for a limit that is gone.
    class Typed final : public Transport {
    public:
        Typed(FakeTransport& inner, FuelGauge& gauge) : inner_(inner), gauge_(gauge) {}

        boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
        request(lol::net::Request request) override {
            return inner_.request(std::move(request));
        }

        boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
        stream(lol::net::Request request, lol::net::OnChunk on_chunk) override {
            auto reply = co_await inner_.stream(std::move(request), std::move(on_chunk));
            if (inner_.requests.size() == 1) {
                gauge_.ask_again();
            }
            co_return reply;
        }

    private:
        FakeTransport& inner_;
        FuelGauge& gauge_;
    };

    World w;
    w.transport.push_fixture("router/429-usage-limit.http");
    w.transport.push_fixture("zai/text.sse");
    Typed typed{w.transport, w.gauge};
    Provider provider{endpoint("zai"), {.transport = typed}};
    auto router = w.router({{&provider, "glm"}});
    RecordingSink sink;
    auto request = hello();
    SECTION("main") {
    }
    SECTION("a subagent, whose wait has an end") {
        request.longest_park = std::chrono::minutes{30};
    }
    REQUIRE(run(router.stream(request, sink)).has_value());
    CHECK(w.transport.requests.size() == 2);
    CHECK(w.clock.sleeps.empty());
    CHECK(w.listener.parks.empty());
}

TEST_CASE("router: an Esc still ends a park that the user could have cut short",
          "[provider][router]") {
    World w;
    StandingClock clock;
    auto router = Router::create({{&w.first, "glm"}},
                                 {.clock = clock, .gauge = w.gauge, .listener = &w.listener});
    REQUIRE(router.has_value());
    w.transport.push_fixture("router/429-usage-limit.http");
    boost::asio::io_context io;
    boost::asio::cancellation_signal esc;
    clock.on_sleep = [&] { esc.emit(boost::asio::cancellation_type::terminal); };
    RecordingSink sink;
    std::optional<std::expected<Message, Error>> reply;
    boost::asio::co_spawn(
        io,
        router->stream(hello(), sink),
        boost::asio::bind_cancellation_slot(
            esc.slot(), [&](const std::exception_ptr& failed, std::expected<Message, Error> r) {
                CHECK_FALSE(failed);
                reply = std::move(r);
            }));
    io.run();
    const auto& outcome = must(reply);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().kind == ErrorKind::cancelled);
    CHECK(w.transport.requests.size() == 1);
}

TEST_CASE("router: a balance other requests still hold is waited for, not the end of a run",
          "[provider][router]") {
    // Failure first: with several agents at work OpenRouter's 402 ended them all, credit or not.
    World w;
    w.transport.push_fixture("openrouter/402-in-flight.http");
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{&w.second, "glm"}});
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    CHECK(w.clock.sleeps == std::vector<milliseconds>{seconds{5}}); // as told
    CHECK(w.listener.parks.empty());
}

TEST_CASE("router: a spending cap goes to the next model, or ends the call, and is not asked again",
          "[provider][router]") {
    struct Case {
        unsigned status;
        const char* body;
    };

    const auto c = GENERATE(
        // platform.claude.com/docs/en/api/rate-limits
        Case{
            400,
            R"({"type":"error","error":{"type":"invalid_request_error","message":"You have )"
            R"(reached your specified API usage limits. You will regain access on 2027-01-01."}})"},
        Case{
            429,
            R"({"type":"error","error":{"type":"rate_limit_error","message":"You have reached )"
            R"(your enforced usage limit.","details":{"error_code":"enforced_spend_limit_reached"}}})"},
        // developers.openai.com/api/docs/guides/error-codes
        Case{429, R"({"error":{"message":"x","code":"api_key_spend_limit_exceeded"}})"},
        Case{429, R"({"error":{"message":"x","code":"organization_usage_limit_exceeded"}})"},
        Case{429, R"({"error":{"message":"x","code":"billing_not_active"}})"},
        // openrouter.ai/docs/api_reference/limits
        Case{403,
             R"({"error":{"code":403,"message":"x","metadata":)"
             R"({"limit_source":"openrouter_workspace_budget"}}})"});
    CAPTURE(c.status, c.body);
    World w;
    w.transport.push(response(c.status, c.body));
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    CHECK(w.listener.failovers == std::vector{std::to_string(c.status) + " → openrouter"});
    CHECK(w.clock.sleeps.empty());

    World alone;
    alone.transport.push(response(c.status, c.body));
    auto single = alone.router({{&alone.first, "glm"}});
    CHECK_FALSE(run(single.stream(hello(), sink)).has_value());
    CHECK(alone.transport.requests.size() == 1);
}

TEST_CASE("router: a 429 the server says not to repeat is not repeated; a 5xx is an outage",
          "[provider][router]") {
    World w;
    w.transport.push(response(429, "over the limit by itself", {{"x-should-retry", "false"}}));
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    CHECK_FALSE(run(router.stream(hello(), sink)).has_value());
    CHECK(w.transport.requests.size() == 1);

    w.transport.push(response(503, "busy", {{"x-should-retry", "false"}}));
    w.transport.push_fixture("zai/text.sse");
    CHECK(run(router.stream(hello(), sink)).has_value());
}

TEST_CASE("router: an empty balance is no quota window, whatever its headers say",
          "[provider][router]") {
    // Failure first: the run waited for an hour, again and again, for money nobody was asked for.
    World w;
    auto spent = fixture("zai/429-balance.http");
    spent.headers.push_back({"retry-after", "3600"});
    w.transport.push(std::move(spent));
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(describe(r.error()).contains("Please recharge"));
    CHECK(w.listener.parks.empty());
    CHECK(w.clock.sleeps.empty());
    CHECK_FALSE(w.gauge.exhausted_until("zai", "glm", w.clock.now()).has_value());
}

TEST_CASE("router: a pause the machine slept through is over when it wakes", "[provider][router]") {
    // The timer stood still for the hour, the wall clock did not.
    class Sleeper final : public Clock {
    public:
        int sleeps = 0;

        [[nodiscard]] SystemTime now() const override { return now_; }

        boost::asio::awaitable<bool> sleep_for(milliseconds duration) override {
            ++sleeps;
            now_ += sleeps == 3 ? milliseconds{std::chrono::hours{2}} : duration;
            co_return true;
        }

    private:
        SystemTime now_ = must(parse_rfc3339("2026-12-14T12:00:00Z"));
    };

    Sleeper clock;
    CHECK(run(sleep_until(clock, clock.now() + std::chrono::hours{1})));
    CHECK(clock.sleeps == 3);
    clock.sleeps = 10;
    CHECK(run(sleep_until(clock, clock.now() + std::chrono::hours{1}, seconds{60})));
    CHECK(clock.sleeps == 12); // set back or not, never longer than that
}

TEST_CASE("router: what a cut reply had used counts toward the cost", "[provider][router]") {
    World w;
    w.transport.push(
        response(200,
                 "event: message_start\ndata: {\"type\":\"message_start\",\"message\":"
                 "{\"usage\":{\"input_tokens\":9000,\"output_tokens\":1}}}\n\n"
                 "event: content_block_delta\ndata: {\"type\":\"content_block_delta\","
                 "\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Hi\"}}\n\n"));
    Provider claude(endpoint("claude", "", Dialect::anthropic), {.transport = w.transport});
    auto router = w.router({{&claude, "m"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(is_cut_off(r.error()));
    REQUIRE(w.listener.usage.size() == 1);
    CHECK(w.listener.usage[0].usage.in == 9000);
    CHECK(r.error().at_most.in == 9000); // reported: only the output is estimated
    CHECK(w.listener.usage[0].estimated);
    CHECK_FALSE(w.listener.usage[0].cost_usd.has_value()); // no price known
}

TEST_CASE("router: an exhausted provider is skipped while another has fuel", "[provider][router]") {
    World w;
    w.gauge.mark_exhausted("zai", "glm", w.clock.now() + std::chrono::hours{2});
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->provider == "openrouter");
    CHECK(w.transport.requests.size() == 1);
    CHECK(w.listener.parks.empty());
}

TEST_CASE("router: a failover drops thinking the next provider did not produce",
          "[provider][router]") {
    World w;
    w.transport.push(status(401));
    w.transport.push_fixture("openrouter/text.sse");
    auto zai = endpoint("zai");
    zai.quirks.replay_reasoning = true;
    auto or_ep = endpoint("openrouter");
    or_ep.quirks.replay_reasoning = true;
    Provider a(zai, {.transport = w.transport});
    Provider b(or_ep, {.transport = w.transport});
    auto router = w.router({{&a, "glm"}, {&b, "glm"}});
    auto req = hello();
    req.messages.push_back(Message{.role = Role::assistant,
                                   .parts = {Thinking{.text = "zai thought"}, Text{"ok"}},
                                   .provider = "zai"});
    req.messages.push_back(Message{.parts = {Text{"go on"}}});
    RecordingSink sink;
    REQUIRE(run(router.stream(req, sink)).has_value());
    REQUIRE(w.transport.requests.size() == 2);
    CHECK(w.transport.requests[0].body.find("zai thought") !=
          std::string::npos); // same provider keeps
    CHECK(w.transport.requests[1].body.find("zai thought") == std::string::npos); // another drops
    CHECK(w.listener.failovers == std::vector<std::string>{"401 → openrouter"});
}

TEST_CASE("router: cost from catalog prices", "[provider][router]") {
    CHECK_THAT(
        must(cost_of(
            Usage{.in = 1'000'000, .out = 500'000, .cache_read = 2'000'000, .cache_write = 0},
            Pricing{.in = 3, .out = 15, .cache_read = 0.3, .cache_write = 3.75})),
        Catch::Matchers::WithinAbs(3 + 7.5 + 0.6, 1e-9));
    // Cached tokens with no published cache price: unknown, not free.
    CHECK_FALSE(cost_of(Usage{.in = 0, .out = 0, .cache_read = 100}, Pricing{.in = 3, .out = 15}));
    CHECK(cost_of(Usage{.in = 10}, Pricing{.in = 3, .out = 15}).has_value());
    // The cap counts them at their upper bound: reads at 3, writes at 3.75 a million.
    CHECK_THAT(
        cost_ceiling(Usage{.in = 0, .out = 0, .cache_read = 1'000'000, .cache_write = 1'000'000},
                     Pricing{.in = 3, .out = 15}),
        Catch::Matchers::WithinAbs(6.75, 1e-9));

    // A long prompt is billed whole at its step's prices, cached tokens counted towards it.
    const Pricing stepped{.in = 1,
                          .out = 2,
                          .cache_read = 0.1,
                          .steps = {{.from = 1000, .in = 5, .out = 10, .cache_read = 0.5}}};
    CHECK_THAT(must(cost_of(Usage{.in = 99, .out = 10, .cache_read = 900}, stepped)),
               Catch::Matchers::WithinAbs((99 + 20 + 90) / 1e6, 1e-12));
    CHECK_THAT(must(cost_of(Usage{.in = 100, .out = 10, .cache_read = 900}, stepped)),
               Catch::Matchers::WithinAbs((500 + 100 + 450) / 1e6, 1e-12));

    World w;
    MemoryKv kv;
    Catalog catalog(w.transport, kv, w.clock);
    w.transport.push(
        response(200,
                 R"({"data":[{"id":"glm","pricing":{"prompt":"0.000001","completion":"0.000002",)"
                 R"("input_cache_read":"0.0000001"}}]})"));
    w.transport.push(response(200, "{}")); // models.dev
    REQUIRE(run(catalog.models(endpoint("zai"))).has_value());
    w.transport.push_fixture("zai/text.sse");
    auto router = w.router({{&w.first, "glm"}}, &catalog);
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    REQUIRE(w.listener.usage.size() == 1);
    REQUIRE(w.listener.usage[0].cost_usd.has_value());
    CHECK_THAT(must(w.listener.usage[0].cost_usd),
               Catch::Matchers::WithinAbs((12 * 1.0 + 5 * 2.0 + 100 * 0.1) / 1e6, 1e-12));
}

TEST_CASE("router: the cap counts hour-long writes a reply reports without the hour split",
          "[provider][router]") {
    // Failure first: a gateway that drops `cache_creation` made hour writes count at 1.25x.
    const auto ceiling = [](bool hour) {
        World w;
        MemoryKv kv;
        Catalog catalog(w.transport, kv, w.clock);
        w.transport.push(response(
            200,
            R"({"data":[{"id":"glm","pricing":{"prompt":"0.000001","completion":"0.000002"}}]})"));
        w.transport.push(response(200, "{}")); // models.dev
        REQUIRE(run(catalog.models(endpoint("zai"))).has_value());
        w.transport.push(response(
            200,
            R"(data: {"choices":[{"index":0,"delta":{"content":"hi"},"finish_reason":"stop"}],)"
            R"("usage":{"prompt_tokens":1000,"completion_tokens":5,)"
            R"("prompt_tokens_details":{"cache_write_tokens":1000}}})"
            "\n\ndata: [DONE]\n\n",
            {{"content-type", "text/event-stream"}}));
        auto router = w.router({{&w.first, "glm"}}, &catalog);
        auto request = hello();
        request.cache_hour = hour;
        RecordingSink sink;
        REQUIRE(run(router.stream(request, sink)).has_value());
        REQUIRE(w.listener.usage.size() == 1);
        return must(w.listener.usage[0].ceiling_usd);
    };
    CHECK_THAT(ceiling(true), Catch::Matchers::WithinAbs((1000 * 1.0 * 2 + 5 * 2.0) / 1e6, 1e-12));
    CHECK_THAT(ceiling(false),
               Catch::Matchers::WithinAbs((1000 * 1.0 * 1.25 + 5 * 2.0) / 1e6, 1e-12));
}

TEST_CASE("router: no park while another target failed for a reason other than fuel",
          "[provider][router]") {
    World w;
    w.transport.push_fixture("router/429-usage-limit.http");
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(503));
    }
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 503);
    CHECK(w.listener.parks.empty());
    CHECK(w.transport.pending() == 0);
}

TEST_CASE("router: cancelling a backoff wait returns cancelled, not an exception",
          "[provider][router]") {
    FakeTransport transport;
    SystemClock clock;
    FuelGauge gauge;
    Provider provider{endpoint("zai"), {.transport = transport}};
    transport.push(status(503));
    auto router = Router::create({{&provider, "glm"}}, {.clock = clock, .gauge = gauge});
    REQUIRE(router.has_value());

    boost::asio::io_context io;
    boost::asio::cancellation_signal cancel;
    std::exception_ptr thrown;
    std::optional<std::expected<Message, Error>> result;
    RecordingSink sink;
    boost::asio::co_spawn(
        io,
        router->stream(hello(), sink),
        boost::asio::bind_cancellation_slot(
            cancel.slot(), [&](std::exception_ptr e, std::expected<Message, Error> r) {
                thrown = e;
                result = std::move(r);
            }));
    boost::asio::steady_timer soon(io, milliseconds{20});
    soon.async_wait([&](boost::system::error_code /*ec*/) {
        cancel.emit(boost::asio::cancellation_type::terminal);
    });
    io.run();
    CHECK_FALSE(thrown);
    const auto& outcome = must(result);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().kind == ErrorKind::cancelled);
    CHECK(transport.requests.size() == 1);
}

TEST_CASE("router: a target skipped for fuel is tried again once its quota is back",
          "[provider][router]") {
    World w;
    w.gauge.mark_exhausted("zai", "glm", w.clock.now() + seconds{5});
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(503)); // openrouter: 1+2+4+8 s of backoff, then gives up
    }
    w.transport.push_fixture("zai/text.sse");
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->provider == "zai");
    CHECK(w.listener.parks.empty());
}

TEST_CASE("router: a quota error after output still marks the provider exhausted",
          "[provider][router]") {
    World w;
    w.transport.push(response(
        200,
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"hi\"}}]}\n\n"
        "data: "
        "{\"error\":{\"code\":429,\"message\":\"limit\",\"resetAt\":\"2026-12-14T13:00:00Z\"}}"
        "\n\n"));
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().output_started);
    CHECK(w.transport.requests.size() == 1); // never retried after output
    CHECK(w.gauge.exhausted_until("zai", "glm", w.clock.now()) ==
          std::optional{must(parse_rfc3339("2026-12-14T13:00:00Z"))});
}

namespace {

// A catalog that prices "glm" at zai: 1, 2 and (cached) 0.1 USD per million tokens.
struct Priced : World {
    MemoryKv kv;
    Catalog catalog{transport, kv, clock};

    Priced() {
        transport.push(response(
            200,
            R"({"data":[{"id":"glm","pricing":{"prompt":"0.000001","completion":"0.000002",)"
            R"("input_cache_read":"0.0000001"}}]})"));
        transport.push(response(200, "{}")); // models.dev
        REQUIRE(run(catalog.models(endpoint("zai"))).has_value());
        transport.requests.clear();
    }
};

// 4 000 bytes: 1 000 tokens, as lol counts them.
Request long_request() {
    return Request{.model = "ignored",
                   .messages = {Message{.parts = {Text{std::string(4000, 'a')}}}},
                   .agent = "main",
                   .session_secret = "s"};
}

} // namespace

TEST_CASE("router: a reply without usage is estimated from its bytes, and says so",
          "[provider][router]") {
    // Failure first: its cost was unknown, so the run's total went blank and --max-cost missed it.
    Priced w;
    w.transport.push(response(200,
                              "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"" +
                                  std::string(400, 'b') +
                                  "\"},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"));
    auto router = w.router({{&w.first, "glm"}}, &w.catalog);
    RecordingSink sink;
    REQUIRE(run(router.stream(long_request(), sink)).has_value());
    REQUIRE(w.listener.usage.size() == 1);
    const auto& record = w.listener.usage[0];
    CHECK(record.estimated);
    CHECK(record.usage == Usage{.in = 1001, .out = 101});
    CHECK_THAT(must(record.cost_usd),
               Catch::Matchers::WithinAbs((1001 * 1.0 + 101 * 2.0) / 1e6, 1e-12));
    // The cap counts three bytes a token: never less than it was.
    CHECK_THAT(must(record.ceiling_usd),
               Catch::Matchers::WithinAbs((1334 * 1.0 + 134 * 2.0) / 1e6, 1e-12));
}

TEST_CASE("router: a reply lol stopped reading costs what was counted, and the rest estimated",
          "[provider][router]") {
    // Failure first: the 10 000 tokens the server had counted were guessed from the bytes.
    Priced w;
    std::string body = "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"ha\"}}],"
                       "\"usage\":{\"prompt_tokens\":10000,\"completion_tokens\":1,"
                       "\"prompt_tokens_details\":{\"cached_tokens\":9000}}}\n\n";
    for (int i = 0; i < 3000; ++i) {
        body += "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"ha\"}}]}\n\n";
    }
    w.transport.push(response(200, std::move(body)));
    auto router = w.router({{&w.first, "glm"}}, &w.catalog);
    RecordingSink sink;
    const auto r = run(router.stream(long_request(), sink));
    REQUIRE(r.has_value());
    REQUIRE(w.listener.usage.size() == 1);
    const auto& record = w.listener.usage[0];
    CHECK(record.estimated);
    CHECK(record.usage.in == 1000);
    CHECK(record.usage.cache_read == 9000);
    CHECK(record.usage.out == 1001); // 2 001 pieces of two bytes
    CHECK(r->usage == record.usage); // the history's size goes by the same count
    CHECK(must(record.ceiling_usd) > must(record.cost_usd));
}

TEST_CASE("router: the cap counts a prompt that may not have been cached, too",
          "[provider][router]") {
    // Failure first: a list that asks nothing for a cache write made the whole prompt free.
    World w;
    MemoryKv kv;
    Catalog catalog{w.transport, kv, w.clock};
    w.transport.push(
        response(200,
                 R"({"data":[{"id":"qwen","pricing":{"prompt":"0.000003","completion":"0.000015",)"
                 R"("input_cache_write":"0"}}]})"));
    w.transport.push(response(200, "{}")); // models.dev
    REQUIRE(run(catalog.models(endpoint("zai"))).has_value());
    w.transport.push(response(200,
                              "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"b\"},"
                              "\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"));
    auto router = w.router({{&w.first, "qwen"}}, &catalog);
    RecordingSink sink;
    REQUIRE(run(router.stream(long_request(), sink)).has_value());
    REQUIRE(w.listener.usage.size() == 1);
    // 4 000 bytes at three a token, one token of output.
    CHECK_THAT(must(w.listener.usage[0].ceiling_usd),
               Catch::Matchers::WithinAbs((1334 * 3.0 + 1 * 15.0) / 1e6, 1e-12));
}

TEST_CASE("router: a reply stopped with Esc is counted, one stopped before it was sent is not",
          "[provider][router]") {
    for (const bool sent : {true, false}) {
        CAPTURE(sent);
        Priced w;
        auto esc = net_error(lol::net::Code::cancelled, "request cancelled");
        esc.sent = sent;
        w.transport.push(std::move(esc));
        auto router = w.router({{&w.first, "glm"}}, &w.catalog);
        RecordingSink sink;
        const auto r = run(router.stream(long_request(), sink));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().kind == ErrorKind::cancelled);
        REQUIRE(w.listener.usage.size() == (sent ? 1 : 0));
        if (sent) {
            CHECK(w.listener.usage[0].estimated);
            CHECK(w.listener.usage[0].usage.in == 1001);
            CHECK(must(w.listener.usage[0].ceiling_usd) > must(w.listener.usage[0].cost_usd));
        }
    }
}

TEST_CASE(
    "router: a request that timed out after it was sent is counted, one the server dropped not",
    "[provider][router]") {
    // The server held the first for the whole idle limit and may have thought all along; a reset
    // before any byte is one that took nothing, and an outage is full of them.
    for (const auto& [code, counted] :
         {std::pair{lol::net::Code::timeout, true}, std::pair{lol::net::Code::closed, false}}) {
        CAPTURE(lol::net::to_string(code));
        Priced w;
        auto lost = net_error(code, "no reply");
        lost.sent = true;
        w.transport.push(std::move(lost));
        w.transport.push_fixture("zai/text.sse");
        auto router = w.router({{&w.first, "glm"}}, &w.catalog);
        RecordingSink sink;
        REQUIRE(run(router.stream(long_request(), sink)).has_value());
        REQUIRE(w.listener.usage.size() == (counted ? 2 : 1));
        CHECK(w.listener.usage.front().estimated == counted);
        CHECK(must(w.listener.usage.front().ceiling_usd) > 0);
    }
}

TEST_CASE("router: a stopped reply of a model without a price has tokens, no cost",
          "[provider][router]") {
    World w; // no catalog: nothing is priced
    auto esc = net_error(lol::net::Code::cancelled, "request cancelled");
    esc.sent = true;
    w.transport.push(std::move(esc));
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    REQUIRE_FALSE(run(router.stream(long_request(), sink)).has_value());
    REQUIRE(w.listener.usage.size() == 1);
    CHECK(w.listener.usage[0].estimated);
    CHECK(w.listener.usage[0].usage.in == 1001);
    CHECK_FALSE(w.listener.usage[0].cost_usd.has_value()); // unknown, never a guess of $0
    CHECK_FALSE(w.listener.usage[0].ceiling_usd.has_value());
}

TEST_CASE("router: an estimate takes for cached what the agent's last request had in the cache",
          "[provider][router]") {
    Priced w;
    w.transport.push(response(
        200,
        R"(data: {"choices":[{"index":0,"delta":{"content":"hi"},"finish_reason":"stop"}],)"
        R"("usage":{"prompt_tokens":900,"completion_tokens":5,)"
        R"("prompt_tokens_details":{"cached_tokens":800}}})"
        "\n\ndata: [DONE]\n\n"));
    auto esc = net_error(lol::net::Code::cancelled, "request cancelled");
    esc.sent = true;
    w.transport.push(esc);
    w.transport.push(esc);
    auto router = w.router({{&w.first, "glm"}}, &w.catalog);
    RecordingSink sink;
    REQUIRE(run(router.stream(long_request(), sink)).has_value());
    REQUIRE_FALSE(run(router.stream(long_request(), sink)).has_value());
    auto other = long_request();
    other.agent = "worker"; // its first request: nothing of it is cached
    REQUIRE_FALSE(run(router.stream(other, sink)).has_value());
    REQUIRE(w.listener.usage.size() == 3);
    CHECK_FALSE(w.listener.usage[0].estimated);
    CHECK(w.listener.usage[1].usage == Usage{.in = 101, .out = 1, .cache_read = 900});
    CHECK(w.listener.usage[2].usage == Usage{.in = 1001, .out = 1});
    // The cap takes nothing for granted.
    CHECK(must(w.listener.usage[1].ceiling_usd) == must(w.listener.usage[2].ceiling_usd));
}

TEST_CASE("router: a cache price the list leaves out makes the cost an estimate",
          "[provider][router]") {
    World w;
    MemoryKv kv;
    Catalog catalog(w.transport, kv, w.clock);
    w.transport.push(response(
        200, R"({"data":[{"id":"glm","pricing":{"prompt":"0.000001","completion":"0.000002"}}]})"));
    w.transport.push(response(200, "{}")); // models.dev
    REQUIRE(run(catalog.models(endpoint("zai"))).has_value());
    w.transport.push_fixture("zai/text.sse"); // 12 in, 5 out, 100 cached
    auto router = w.router({{&w.first, "glm"}}, &catalog);
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    REQUIRE(w.listener.usage.size() == 1);
    CHECK(w.listener.usage[0].estimated);
    CHECK_THAT(must(w.listener.usage[0].cost_usd),
               Catch::Matchers::WithinAbs((12 + 100 + 5 * 2.0) / 1e6, 1e-12));
}

TEST_CASE("router: a model out of quota behind a gateway leaves the gateway's other models alone",
          "[provider][router]") {
    // Failure first: one worker's spent GLM plan parked main's Claude until the plan's reset.
    World w;
    Provider mar(endpoint("mar"), {.transport = w.transport});
    w.transport.push_fixture("router/429-usage-limit.http"); // glm: back at 13:00
    w.transport.push_fixture("openrouter/text.sse");
    w.transport.push_fixture("openrouter/text.sse");
    auto worker = w.router({{&mar, "glm"}, {&w.second, "glm"}});
    auto main = w.router({{&mar, "claude"}});
    RecordingSink sink;
    REQUIRE(run(worker.stream(hello(), sink)).has_value());
    const auto r = run(main.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->provider == "mar");
    CHECK(w.listener.parks.empty());
}

namespace {

// The fallbacks as a hub gives them, and which were looked up, in order.
struct Lookups {
    std::vector<std::optional<Target>> fallbacks;
    std::vector<std::size_t> asked;

    boost::asio::awaitable<std::optional<Target>> look_up(std::size_t nth) {
        asked.push_back(nth);
        co_return fallbacks.at(nth);
    }

    Router router(World& w, std::vector<Target> targets) {
        auto made = Router::create(std::move(targets),
                                   {.clock = w.clock,
                                    .gauge = w.gauge,
                                    .listener = &w.listener,
                                    .fallbacks = fallbacks.size(),
                                    .fallback = [this](std::size_t nth) { return look_up(nth); }});
        REQUIRE(made.has_value());
        return std::move(*made);
    }
};

// What a target says to the tiny request. Not a coroutine of the lambda that is asked: that one's
// captures would have to outlive it.
boost::asio::awaitable<bool> says(bool answers) {
    co_return answers;
}

} // namespace

TEST_CASE("router: a fallback is looked up by the first call that needs it, not before",
          "[provider][router]") {
    World w;
    Lookups known{.fallbacks = {Target{&w.second, "glm-b"}}, .asked = {}};
    auto router = known.router(w, {{&w.first, "glm"}});
    RecordingSink sink;
    w.transport.push_fixture("zai/text.sse");
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    CHECK(known.asked.empty()); // the first ref answered

    w.transport.push(status(401));
    w.transport.push_fixture("openrouter/text.sse");
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->model == "glm-b");
    CHECK(known.asked.size() == 1);
    CHECK(w.listener.failovers == std::vector<std::string>{"401 → openrouter"});
    CHECK(w.listener.skips.empty());

    // Out of fuel at the first: the same way, and no pause while another can answer.
    w.gauge.mark_exhausted("zai", "glm", w.clock.now() + std::chrono::hours{2});
    w.transport.push_fixture("openrouter/text.sse");
    CHECK(run(router.stream(hello(), sink)).has_value());
    CHECK(w.listener.parks.empty());
    CHECK(w.listener.skips == std::vector<std::string>{"glm → glm-b"});

    // A 400 fails anywhere: nobody is looked up for it.
    w.gauge.mark_exhausted("zai", "glm", w.clock.now());
    w.transport.push_fixture("router/400-context.http");
    CHECK_FALSE(run(router.stream(hello(), sink)).has_value());
    CHECK(known.asked.size() == 2);
}

TEST_CASE("router: the next fallback is looked up only when the one before it is no help",
          "[provider][router]") {
    World w;
    Provider personal(endpoint("mine", "personal"), {.transport = w.transport});
    Lookups known{.fallbacks = {std::nullopt, // not usable now
                                Target{&personal, "glm-p"},
                                Target{&w.second, "glm-c"},
                                Target{&w.second, "glm-d"}},
                  .asked = {}};
    auto router = known.router(w, {{&w.first, "glm"}});
    RecordingSink sink;
    w.transport.push(status(403));
    w.transport.push_fixture("openrouter/text.sse");
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->model == "glm-c"); // never the other profile's
    CHECK(known.asked == std::vector<std::size_t>{0, 1, 2});

    // All of them, in order, and the first error when none answers, the others behind it.
    known.asked.clear();
    for (int i = 0; i < 3; ++i) {
        w.transport.push(status(403));
    }
    const auto none = run(router.stream(hello(), sink));
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().model == "glm");
    REQUIRE(none.error().no_help.size() == 2);
    CHECK(none.error().no_help[0].model == "glm-c");
    CHECK(none.error().no_help[1].model == "glm-d");
    CHECK(known.asked == std::vector<std::size_t>{0, 1, 2, 3});
}

TEST_CASE("router: with every target out of fuel the pause ends with whoever is back first",
          "[provider][router]") {
    // The fallback looked up before the pause is asked after it, and not looked up again.
    World w;
    Lookups known{.fallbacks = {Target{&w.second, "glm-b"}}, .asked = {}};
    auto router = known.router(w, {{&w.first, "glm"}});
    w.gauge.mark_exhausted("zai", "glm", w.clock.now() + std::chrono::hours{2}, "team plan");
    w.gauge.mark_exhausted(
        "openrouter", "glm-b", w.clock.now() + std::chrono::hours{1}, "spare key");
    w.transport.push_fixture("openrouter/text.sse");
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->model == "glm-b");
    CHECK(w.listener.parks.size() == 1);
    CHECK(known.asked.size() == 1);
    CHECK(w.listener.skips == std::vector<std::string>{"glm → glm-b"});
    // The pause is the asked model's, the time and the account are those of who is back first.
    CHECK(w.listener.parked.model == "zai/glm");
    CHECK(w.listener.parked.stand_in == "openrouter/glm-b");
    CHECK(w.listener.parked.accounts == "spare key");
}

constexpr std::string_view kPoolEmpty = R"({"error":{"message":"rate limited","router":{
    "retryable":true,"reset_at":"2026-12-14T17:00:00.000Z","retry_after_s":18000,"accounts":[
    {"account":"acct_1","label":"team plan","state":"cooling-down","reset_at":"2026-12-14T17:00:00Z"},
    {"account":"acct_2","label":"chat plan","state":"model-unsupported","reset_at":null},
    {"account":"acct_3","label":null,"provider":"zai","state":"cooling-down","reset_at":"2026-12-14T18:00:00Z"}]}}})";

TEST_CASE("router: a pause says which model is out of fuel, and whose accounts",
          "[provider][router]") {
    World w;
    w.transport.push(response(429, std::string{kPoolEmpty}));
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    CHECK(w.listener.parks.size() == 1);
    CHECK(w.listener.parked.model == "zai/glm");
    CHECK(w.listener.parked.stand_in.empty());
    // Not the one that does not serve it. Without a name its provider has to do.
    CHECK(w.listener.parked.accounts == "team plan, zai");
}

TEST_CASE("router: a caller that main waits for is not parked for longer than it allows",
          "[provider][router]") {
    // A worker sat out a weekly limit, and the run with it: nobody was told.
    World w;
    const auto back = w.clock.now() + std::chrono::hours{2};
    w.gauge.mark_exhausted("zai", "glm", back, "team plan");
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    auto request = hello();
    SECTION("an hour is too long") {
        request.longest_park = std::chrono::hours{1};
    }
    SECTION("no wait at all: it has another model to turn to") {
        request.wait_out_outages = false;
    }
    const auto r = run(router.stream(request, sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().back_at == back);
    CHECK(can_fail_over(r.error())); // the next model of a role's list is asked
    CHECK(r.error().model == "glm");
    CHECK(w.listener.parks.empty());
    CHECK(w.transport.requests.empty());
}

TEST_CASE("router: a wait that its caller allows is waited out", "[provider][router]") {
    World w;
    w.gauge.mark_exhausted("zai", "glm", w.clock.now() + std::chrono::minutes{50});
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    auto request = hello();
    request.longest_park = std::chrono::hours{1};
    REQUIRE(run(router.stream(request, sink)).has_value());
    CHECK(w.listener.parks.size() == 1);
}

TEST_CASE("router: with reasoning off, only a target its list says can think is told so",
          "[provider][router][reasoning]") {
    // Left out, most models that think do so at their dearest level; one that cannot refuses it.
    World w;
    Provider openrouter{Endpoint{.name = "openrouter",
                                 .base_url = "https://openrouter.ai/api/v1",
                                 .key = "k",
                                 .dialect = Dialect::openai_chat,
                                 .quirks = quirks_for_host("openrouter.ai")},
                        {.transport = w.transport}};
    w.transport.push(status(403));
    w.transport.push_fixture("openrouter/text.sse");
    auto router =
        w.router({{.provider = &openrouter, .model = "z-ai/glm-5.3:free", .reasons = false},
                  {.provider = &openrouter, .model = "moonshotai/kimi-k2.6", .reasons = true}});
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    REQUIRE(w.transport.requests.size() == 2);
    const auto body = [&](std::size_t i) {
        return boost::json::parse(w.transport.requests[i].body).as_object();
    };
    CHECK_FALSE(body(0).contains("reasoning"));
    REQUIRE(body(1).contains("reasoning"));
    CHECK(body(1).at("reasoning").at("effort") == "none");
}

TEST_CASE("router: a target that hit its quota this turn is tried again once it is back",
          "[provider][router]") {
    World w;
    auto limited = status(429);
    limited.headers = {{"retry-after", "61"}}; // a quota wait: no retries on zai
    w.transport.push(std::move(limited));
    for (int i = 0; i < 5; ++i) {
        auto busy = status(503);
        busy.headers = {{"retry-after", "30"}}; // openrouter waits 4 × 30 s, then gives up
        w.transport.push(std::move(busy));
    }
    w.transport.push_fixture("zai/text.sse");
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->provider == "zai");
    CHECK(w.listener.parks.empty());
}

TEST_CASE("router: a dialect-prefixed model id is priced from the plain listing",
          "[provider][router]") {
    World w;
    MemoryKv kv;
    Catalog catalog(w.transport, kv, w.clock);
    // OpenRouter's own /models pricing, authoritative for OpenRouter: a conflicting models.dev
    // rate must not replace it.
    w.transport.push(response(
        200,
        R"({"data":[{"id":"openai/gpt-test","pricing":{"prompt":"0.000001","completion":"0.000002",)"
        R"("input_cache_read":"0.0000001"}}]})"));
    w.transport.push(response(
        200,
        R"({"openrouter":{"id":"openrouter","models":{"openai/gpt-test":{"id":"openai/gpt-test",)"
        R"("cost":{"input":99,"output":99,"cache_read":99}}}}})"));
    auto listing = endpoint("zai");
    listing.base_url = "https://openrouter.ai/api/v1";
    REQUIRE(run(catalog.models(listing)).has_value());
    w.transport.push_fixture("zai/text.sse"); // usage: 12 in, 5 out, 100 cache read
    auto router = w.router({{&w.first, "anthropic/openai/gpt-test"}}, &catalog);
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    REQUIRE(w.listener.usage.size() == 1);
    CHECK_THAT(must(w.listener.usage[0].cost_usd),
               Catch::Matchers::WithinAbs((12 * 1.0 + 5 * 2.0 + 100 * 0.1) / 1e6, 1e-12));
}

TEST_CASE("router: reasoning goes only to a target that reasons, decided per target",
          "[provider][router][reasoning][failover]") {
    World w;
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(503));
    }
    w.transport.push_fixture("openrouter/text.sse");
    // a reasons, b does not: b would refuse the parameter with a 400, which fails over nowhere.
    auto router = w.router({{.provider = &w.first, .model = "glm-a", .reasons = true},
                            {.provider = &w.second, .model = "glm-b", .reasons = false}});
    auto request = hello();
    request.reasoning = Reasoning::high;
    RecordingSink sink;
    REQUIRE(run(router.stream(request, sink)).has_value());
    REQUIRE(w.transport.requests.size() == 6);
    const auto effort = [&](std::size_t i) {
        const auto body = boost::json::parse(w.transport.requests[i].body).as_object();
        return body.contains("reasoning_effort");
    };
    CHECK(effort(0));
    CHECK_FALSE(effort(5));
}

TEST_CASE("router: a level a target does not take becomes the highest it does",
          "[provider][router][reasoning]") {
    using R = Reasoning;
    const auto sent = [](R wanted, std::vector<R> takes) {
        World w;
        w.transport.push_fixture("openrouter/text.sse");
        auto router = w.router({{.provider = &w.first, .model = "m", .efforts = std::move(takes)}});
        auto request = hello();
        request.reasoning = wanted;
        RecordingSink sink;
        REQUIRE(run(router.stream(request, sink)).has_value());
        const auto body = boost::json::parse(w.transport.requests.at(0).body).as_object();
        return std::string{body.at("reasoning_effort").as_string()};
    };
    const std::vector all{R::low, R::medium, R::high, R::xhigh, R::max};
    CHECK(sent(R::max, all) == "max");
    CHECK(sent(R::xhigh, all) == "xhigh");
    CHECK(sent(R::max, {R::low, R::high, R::xhigh}) == "xhigh");
    CHECK(sent(R::xhigh, {R::low, R::high, R::max}) == "high"); // never more than was asked for
    CHECK(sent(R::max, {}) == "high");       // nobody says what it takes: another word may be a 400
    CHECK(sent(R::low, {R::high}) == "low"); // up to high the quirks know the words
}

TEST_CASE(
    "router: a level the model list names goes out as asked, whatever its vendor's others take",
    "[provider][router][reasoning]") {
    using R = Reasoning;
    FakeTransport transport;
    FakeClock clock;
    FuelGauge gauge;
    const auto sent = [&](std::string base, std::string model, R wanted, std::vector<R> takes) {
        const auto before = transport.requests.size();
        transport.push_fixture("openrouter/text.sse");
        const auto quirks = quirks_for_host(host_of(base));
        Provider provider({.name = "p", .base_url = std::move(base), .key = "k", .quirks = quirks},
                          {.transport = transport});
        auto router = Router::create(
            {{.provider = &provider, .model = std::move(model), .efforts = std::move(takes)}},
            {.clock = clock, .gauge = gauge});
        REQUIRE(router.has_value());
        auto request = hello();
        request.reasoning = wanted;
        RecordingSink sink;
        REQUIRE(run(router->stream(request, sink)).has_value());
        const auto body = boost::json::parse(transport.requests.at(before).body).as_object();
        const auto* level = body.if_contains("reasoning_effort");
        return level != nullptr ? std::string{level->as_string()} : std::string{"unsaid"};
    };
    // Failure first: Kimi's flash model has a medium, its larger ones have none, and all of them
    // were told `high` for it.
    const std::string kimi = "https://api.moonshot.ai/v1";
    CHECK(sent(kimi, "kimi-k3.2-flash", R::medium, {R::low, R::medium, R::high, R::max}) ==
          "medium");
    CHECK(sent(kimi, "kimi-k3.1-pro", R::medium, {R::low, R::high, R::max}) == "high");
    CHECK(sent(kimi, "kimi-k3.1-pro", R::medium, {}) == "high");
    // Failure first: Alibaba's host was told to think and never how much, so a Qwen thought at its
    // own level, xhigh, whatever the user had set.
    const std::string alibaba = "https://dashscope-intl.aliyuncs.com/compatible-mode/v1";
    CHECK(sent(alibaba, "qwen3.8-max", R::low, {R::low, R::medium, R::xhigh}) == "low");
    CHECK(sent(alibaba, "qwen3.8-max", R::medium, {R::low, R::medium, R::xhigh}) == "medium");
    CHECK(sent(alibaba, "qwen3.8-max", R::xhigh, {R::low, R::medium, R::xhigh}) == "xhigh");
    CHECK(sent(alibaba, "qwen3.5-plus", R::low, {}) == "unsaid"); // it may not know the word
}

TEST_CASE("router: a gateway's refusal no wait cures ends the call at once with its sentence",
          "[provider][router]") {
    for (const auto* fixture :
         {"router/503-no-healthy-human.http", "router/502-upstream-auth.http"}) {
        INFO(fixture);
        World w;
        w.transport.push_fixture(fixture);
        w.transport.push_fixture("openrouter/text.sse");
        auto router = w.router({{&w.first, "glm-a"}, {&w.second, "glm-b"}});
        RecordingSink sink;
        const auto r = run(router.stream(hello(), sink));
        REQUIRE_FALSE(r.has_value());
        CHECK(w.transport.requests.size() == 1);
        CHECK(w.clock.sleeps.empty());
        CHECK(w.listener.failovers.empty());
        CHECK_FALSE(is_retryable(r.error()));
        CHECK(describe(r.error()).contains("https://router.example.test/accounts"));
    }
}

TEST_CASE("router: a gateway that may recover is tried once, its wait left to the caller",
          "[provider][router]") {
    World w;
    w.transport.push_fixture("router/503-no-healthy-capacity.http");
    auto router = w.router({{&w.first, "glm-a"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(w.transport.requests.size() == 1); // each try walks every account behind it
    CHECK(w.clock.sleeps.empty());
    CHECK(is_retryable(r.error()));
    const auto verdict = gateway_verdict(r.error());
    REQUIRE(verdict);
    CHECK(must(verdict).retryable);
    CHECK(must(verdict).retry_after == seconds{42});
    CHECK_FALSE(gateway_verdict(Error{.kind = ErrorKind::http, .status = 503, .body = "busy"}));
}

TEST_CASE("router: retry-after 0 keeps the ladder, and the spread differs by roll",
          "[provider][router]") {
    const auto sleeps = [](std::function<double()> roll) {
        World w;
        for (int i = 0; i < 5; ++i) {
            w.transport.push(response(429, "slow", {{"retry-after", "0"}}));
        }
        auto made = Router::create({{&w.first, "glm"}},
                                   {.clock = w.clock, .gauge = w.gauge, .roll = std::move(roll)});
        REQUIRE(made.has_value());
        RecordingSink sink;
        REQUIRE_FALSE(run(made->stream(hello(), sink)).has_value());
        return w.clock.sleeps;
    };
    CHECK(sleeps({}) == std::vector<milliseconds>{seconds{1}, seconds{2}, seconds{4}, seconds{8}});
    const auto a = sleeps([] { return 0.25; });
    const auto b = sleeps([] { return 0.75; });
    CHECK(a == std::vector<milliseconds>{
                   milliseconds{1050}, milliseconds{2100}, milliseconds{4200}, milliseconds{8400}});
    CHECK(a != b);
    for (std::size_t i = 0; i < b.size(); ++i) {
        CHECK(b[i] >= Router::kBackoff.at(i));
    }
}

TEST_CASE("router: a server that asks for a long wait is left to the next model, or to the caller",
          "[provider][router]") {
    // Failure first: a 503 with `retry-after: 3600` was an hour of silence inside the call.
    World w;
    const auto closed = response(503, "maintenance", {{"retry-after", "3600"}});
    w.transport.push(closed);
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{&w.first, "glm-5.4"}, {&w.second, "z-ai/glm-5.4"}});
    NullSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    CHECK(w.clock.sleeps.empty());

    w.transport.push(closed);
    w.transport.push(closed);
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(is_retryable(r.error()));
    CHECK(retry_after(r.error().headers, w.clock.now()) == seconds{3600});
    CHECK(w.clock.sleeps.empty());
}

TEST_CASE("router: of targets that are all down, the one that is back first says when to ask again",
          "[provider][router]") {
    // Failure first: the last one's word stood for all. A stand-in in maintenance for an hour put a
    // run to sleep whose own model was back in seconds, and of a first model that said when it is
    // back, nothing was left behind a stand-in that did not.
    struct Case {
        std::vector<std::pair<unsigned, const char*>> say; // status, retry-after ("" none)
        std::string who;
        std::optional<milliseconds> wait;
    };

    const auto c = GENERATE(values<Case>({
        {{{503, ""}, {503, "3600"}}, "zai", seconds{0}},
        {{{503, "600"}, {503, ""}}, "openrouter", seconds{0}},
        {{{503, "600"}, {503, "1800"}}, "zai", seconds{600}},
        {{{503, "1800"}, {503, "600"}}, "openrouter", seconds{600}},
        {{{429, "120"}, {503, "3600"}}, "openrouter", seconds{120}}, // a quota that is back sooner
        {{{503, ""}, {503, ""}}, "openrouter", std::nullopt},
        {{{401, ""}, {503, "600"}}, "openrouter", seconds{600}}, // no wait cures the first
        {{{503, "600"}, {401, ""}}, "zai", seconds{600}},        // nor is the last a reason to end
        {{{503, ""}, {401, ""}, {503, "3600"}}, "zai", seconds{0}},
    }));
    World w;
    std::string said; // for a red case
    for (const auto& [code, told] : c.say) {
        const bool named = !std::string_view{told}.empty();
        said += std::format("{} {}, ", code, named ? told : "-");
        // One that says nothing is asked five times, before the next is.
        for (int i = 0; i < (named || code == 401 ? 1 : 5); ++i) {
            w.transport.push(named ? response(code, "down", {{"retry-after", told}})
                                   : response(code, "down"));
        }
    }
    Provider third{endpoint("third"), {.transport = w.transport}};
    std::vector<Target> targets{{&w.first, "glm"}, {&w.second, "glm"}, {&third, "glm"}};
    targets.resize(c.say.size());
    auto router = w.router(std::move(targets));
    NullSink sink;
    const auto r = run(router.stream(hello(), sink));
    CAPTURE(said);
    REQUIRE_FALSE(r.has_value());
    CHECK(w.transport.pending() == 0);
    CHECK(w.listener.parks.empty());
    CHECK(r.error().provider == c.who);
    CHECK(retry_after(r.error().headers, w.clock.now()) == c.wait);
}

TEST_CASE("router: a gateway's word on when to ask again does not outlast another target",
          "[provider][router]") {
    World w;
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(503));
    }
    w.transport.push_fixture("router/503-no-healthy-capacity.http"); // in 42 s
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    NullSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().provider == "zai");
    CHECK_FALSE(gateway_verdict(r.error()));
    CHECK(retry_after(r.error().headers, w.clock.now()) == seconds{0});
}

TEST_CASE("router: a retry-after past the longest park is no wait, the ladder is",
          "[provider][router]") {
    World w;
    w.transport.push(response(429, "slow", {{"retry-after", "100000000"}})); // over three years
    w.transport.push_fixture("zai/text.sse");
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    CHECK(w.clock.sleeps == std::vector<milliseconds>{seconds{1}});
}

TEST_CASE("router: an agent that waited past five minutes gets hour-long cache marks",
          "[provider][router]") {
    World w;
    Provider claude{Endpoint{.name = "anthropic",
                             .base_url = "https://api.anthropic.com",
                             .key = "k",
                             .dialect = Dialect::anthropic},
                    {.transport = w.transport}};
    for (int i = 0; i < 4; ++i) {
        w.transport.push_fixture("anthropic/text.sse");
    }
    auto router = w.router({{&claude, "claude-opus-5-5"}});
    auto request = hello();
    request.system = "You are lol.";
    request.session_secret = "s";
    request.agent = "main";
    RecordingSink sink;
    REQUIRE(run(router.stream(request, sink)).has_value());
    // Still cached after four and a half: another mark now would write all of it again.
    w.clock.advance(std::chrono::seconds{270});
    REQUIRE(run(router.stream(request, sink)).has_value());
    w.clock.advance(std::chrono::minutes{6});
    REQUIRE(run(router.stream(request, sink)).has_value());
    w.clock.advance(std::chrono::seconds{10});
    REQUIRE(run(router.stream(request, sink)).has_value()); // once long, it stays long
    const auto has_ttl = [&](std::size_t i) {
        return w.transport.requests.at(i).body.contains(R"("ttl":"1h")");
    };
    CHECK_FALSE(has_ttl(0));
    CHECK_FALSE(has_ttl(1));
    CHECK(has_ttl(2));
    CHECK(has_ttl(3));
}

namespace {

// Main on Claude at `base`, its first request answered and cached.
struct WarmWorld : World {
    MemoryKv kv;
    Provider claude;
    Router asks;
    Request request = hello();

    static constexpr std::string_view kRead =
        R"({"id":"msg_1","type":"message","role":"assistant","content":[],"stop_reason":"max_tokens",)"
        R"("usage":{"input_tokens":0,"output_tokens":0,"cache_read_input_tokens":150000,)"
        R"("cache_creation_input_tokens":0}})";

    explicit WarmWorld(std::string base = "https://api.anthropic.com")
        : claude{Endpoint{.name = "anthropic",
                          .base_url = base,
                          .key = "k",
                          .dialect = Dialect::anthropic,
                          .quirks = quirks_for_host(host_of(base))},
                 {.transport = transport, .cache = &kv}}
        , asks(router({{.provider = &claude, .model = "claude-opus-5-5"}})) {
        request.system = "You are lol.";
        request.tools.push_back(ToolDef{.name = "read", .schema = {{"type", "object"}}});
        request.max_tokens = 32000;
        request.reasoning = Reasoning::low;
        request.session_secret = "s";
        request.agent = "main";
        ask();
    }

    void ask() {
        transport.push_fixture("anthropic/text.sse");
        NullSink sink;
        REQUIRE(run(asks.stream(request, sink)).has_value());
    }

    void reads() { transport.push(response(200, std::string{kRead})); }

    Usage keep() {
        auto again = request;
        again.keep_warm = true;
        NullSink sink;
        const auto r = run(asks.stream(again, sink));
        REQUIRE(r.has_value()); // whatever comes of it: nobody has to hear of it
        CHECK(r->parts.empty());
        return r->usage;
    }

    [[nodiscard]] bool hour(std::size_t i) const {
        return transport.requests.at(i).body.contains(R"("ttl":"1h")");
    }
};

} // namespace

TEST_CASE("router: a cache that is kept warm over a wait is neither written anew nor for an hour",
          "[provider][router][cache]") {
    // Failure first: after ten minutes of a test suite the whole context was written again, at
    // twice the input price, and all that came after it at that price too.
    WarmWorld w;
    for (int i = 0; i < 3; ++i) {
        w.clock.advance(std::chrono::minutes{4});
        w.reads();
        CHECK(w.keep().cache_read == 150'000);
    }
    w.clock.advance(std::chrono::minutes{4});
    w.ask();
    REQUIRE(w.transport.requests.size() == 5);
    CHECK_FALSE(w.hour(4));
    // The same prompt under the same marks, and no reply asked for, as the vendor documents it.
    auto first = boost::json::parse(w.transport.requests[0].body).as_object();
    auto kept = boost::json::parse(w.transport.requests[1].body).as_object();
    CHECK(kept.at("max_tokens") == 0);
    CHECK_FALSE(kept.contains("stream")); // with it: a 400
    for (const auto* of_the_reply : {"max_tokens", "stream"}) {
        first.erase(of_the_reply);
        kept.erase(of_the_reply);
    }
    CHECK(boost::json::value(first) == boost::json::value(kept));
    // Counted like any other, for /usage and --max-cost.
    REQUIRE(w.listener.usage.size() == 5);
    CHECK(w.listener.usage[1].agent == "main");
    CHECK(w.listener.usage[1].usage == Usage{.cache_read = 150'000});
    CHECK(w.listener.answers.size() == 2); // and no answer of the model's
}

TEST_CASE("router: a host without that request gets none, and one that refuses it no second one",
          "[provider][router][cache]") {
    SECTION("a gateway: nobody says what it makes of it, or bills for it") {
        WarmWorld w{"https://router.example.com"};
        w.clock.advance(std::chrono::minutes{4});
        CHECK(w.keep() == Usage{});
        CHECK(w.transport.requests.size() == 1);
    }
    SECTION("refused: hour marks from the next long wait on, as before") {
        WarmWorld w;
        w.clock.advance(std::chrono::minutes{4});
        w.transport.push(response(400,
                                  R"({"type":"error","error":{"type":"invalid_request_error",)"
                                  R"("message":"max_tokens: must be greater than 0"}})"));
        CHECK(w.keep() == Usage{});
        CHECK(w.keep() == Usage{});
        CHECK(w.transport.requests.size() == 2);
        CHECK_FALSE(w.claude.quirks_for("claude-opus-5-5").keep_warm);
        CHECK(w.kv.values.size() == 1); // for a week
        w.clock.advance(std::chrono::minutes{2});
        w.ask();
        CHECK(w.hour(2));
    }
    SECTION("no credit, a spend cap, or a 400 of another matter: nothing learnt, nobody told") {
        // Failure first: after a top-up every long wait wrote the context anew, for a week.
        WarmWorld w;
        w.clock.advance(std::chrono::minutes{4});
        const auto refusal = GENERATE(as<std::string>{},
                                      fixture("anthropic/400-credit.http").body,
                                      R"({"type":"error","error":{"type":"invalid_request_error",)"
                                      R"("message":"You have reached your specified API usage )"
                                      R"(limits. You will regain access on 2027-02-01."}})",
                                      fixture("anthropic/400-content.http").body);
        CAPTURE(refusal);
        w.transport.push(response(400, refusal));
        CHECK(w.keep() == Usage{});
        CHECK(w.claude.quirks_for("claude-opus-5-5").keep_warm);
        CHECK(w.kv.values.empty());
        // The next request of the agent's meets it, and that one is told.
        CHECK(w.listener.usage.size() == 1);
        CHECK(w.listener.answers.size() == 1);
        CHECK(w.listener.failovers.empty());
        CHECK(w.listener.parks.empty());
        CHECK(w.listener.skips.empty());
        CHECK(w.listener.again.empty());
        w.ask();
        w.clock.advance(std::chrono::minutes{4});
        w.reads();
        CHECK(w.keep().cache_read == 150'000);
    }
    SECTION("down for now: no refusal, and not asked on") {
        WarmWorld w;
        w.clock.advance(std::chrono::minutes{4});
        w.transport.push(response(529, "overloaded"));
        CHECK(w.keep() == Usage{});
        CHECK(w.transport.requests.size() == 2);
        CHECK(w.clock.sleeps.empty());
        CHECK(w.claude.quirks_for("claude-opus-5-5").keep_warm);
    }
    SECTION("gone already: it would be written anew") {
        WarmWorld w;
        w.clock.advance(std::chrono::minutes{5});
        CHECK(w.keep() == Usage{});
        CHECK(w.transport.requests.size() == 1);
    }
    SECTION("marked for an hour: that lasts without it") {
        WarmWorld w;
        w.clock.advance(std::chrono::minutes{6});
        w.ask();
        CHECK(w.hour(1));
        w.clock.advance(std::chrono::minutes{4});
        CHECK(w.keep() == Usage{});
        CHECK(w.transport.requests.size() == 2);
    }
}

TEST_CASE(
    "router: stopped with an Esc, a request that keeps the cache counts as the reading it was",
    "[provider][router][cache]") {
    WarmWorld w;
    w.clock.advance(std::chrono::minutes{4});
    auto esc = net_error(lol::net::Code::cancelled, "cancelled");
    esc.sent = true;
    w.transport.push(std::move(esc));
    auto again = w.request;
    again.keep_warm = true;
    NullSink sink;
    const auto r = run(w.asks.stream(again, sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::cancelled);
    REQUIRE(w.listener.usage.size() == 2);
    CHECK(w.listener.usage[1].estimated);
    CHECK(w.listener.usage[1].usage == Usage{.cache_read = 112});
}

TEST_CASE("router: an agent idle past its hour-long marks is forgotten", "[provider][router]") {
    // Failure first: one entry per worker ever spawned, kept for the whole run.
    World w;
    auto router = w.router({{&w.first, "glm"}});
    auto request = hello();
    request.session_secret = "s";
    RecordingSink sink;
    for (int i = 0; i < 50; ++i) {
        w.transport.push_fixture("zai/text.sse");
        request.agent = std::format("worker:{}", i);
        REQUIRE(run(router.stream(request, sink)).has_value());
        w.clock.advance(std::chrono::minutes{10});
    }
    // Ten minutes apart: only the agents of the last hour are kept.
    CHECK(router.remembered_agents() <= 7);
}

TEST_CASE("router: an hour-long cache write costs twice the input price", "[provider][router]") {
    const Pricing price{.in = 5, .out = 25, .cache_read = 0.5, .cache_write = 6.25};
    const Usage five{.in = 0, .out = 0, .cache_write = 1'000'000};
    const Usage hour{.in = 0, .out = 0, .cache_write = 1'000'000, .cache_write_hour = 1'000'000};
    CHECK_THAT(must(cost_of(five, price)), Catch::Matchers::WithinAbs(6.25, 1e-9));
    CHECK_THAT(must(cost_of(hour, price)), Catch::Matchers::WithinAbs(10.0, 1e-9));
    CHECK_THAT(cost_ceiling(hour, Pricing{.in = 5, .out = 25}),
               Catch::Matchers::WithinAbs(10.0, 1e-9));
    // Hour-only writes need no five-minute price: the input price makes them exact.
    CHECK_THAT(must(cost_of(hour, Pricing{.in = 5, .out = 25, .cache_read = 0.5})),
               Catch::Matchers::WithinAbs(10.0, 1e-9));
    const Usage mixed{.in = 0, .out = 0, .cache_write = 2'000'000, .cache_write_hour = 1'000'000};
    CHECK_FALSE(cost_of(mixed, Pricing{.in = 5, .out = 25, .cache_read = 0.5}));
}

TEST_CASE("router: a usage record names the agent that asked", "[provider][router]") {
    World w;
    w.transport.push_fixture("zai/text.sse");
    auto router = w.router({{&w.first, "glm"}});
    auto request = hello();
    request.agent = "worker:src/net";
    RecordingSink sink;
    REQUIRE(run(router.stream(request, sink)).has_value());
    REQUIRE(w.listener.usage.size() == 1);
    CHECK(w.listener.usage[0].agent == "worker:src/net");
}

TEST_CASE("router: one tiny request says whether a target answers at all", "[provider][router]") {
    World w;
    auto router = w.router({{&w.first, "glm"}});
    Request like = hello();
    like.system = "the agent's own words";
    like.tools.push_back(ToolDef{.name = "read"});
    like.agent = "worker:1";
    like.max_tokens = 32000;
    w.transport.push_fixture("openrouter/text.sse");
    CHECK(run(router.answers_at_all(router.targets().front(), like, {})));
    REQUIRE(w.transport.requests.size() == 1);
    const auto& body = w.transport.requests[0].body;
    CHECK(body.contains("\"max_tokens\":16"));
    CHECK_FALSE(body.contains("the agent's own words"));
    CHECK_FALSE(body.contains("read"));
    REQUIRE(w.listener.usage.size() == 1); // counted like any other
    CHECK(w.listener.usage[0].agent == "worker:1");

    // Asked once, whatever comes: no ladder, and only a reply is an answer.
    for (const unsigned code : {500U, 503U, 400U, 401U}) {
        CAPTURE(code);
        w.transport.requests.clear();
        w.transport.push(status(code));
        CHECK_FALSE(run(router.answers_at_all(router.targets().front(), like, {})));
        CHECK(w.transport.requests.size() == 1);
    }
    CHECK(w.clock.sleeps.empty());

    // A key that ran out is renewed for it as for any other.
    w.transport.push(status(401));
    w.transport.push_fixture("openrouter/text.sse");
    CHECK(run(router.answers_at_all(router.targets().front(),
                                    like,
                                    [](const Target&, const std::string&)
                                        -> boost::asio::awaitable<bool> { co_return true; })));
}

TEST_CASE("router: a 5xx is this request's fault once every target broke on it and answers others",
          "[provider][router]") {
    World w;
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    std::vector<std::string> asked;
    const std::string down = GENERATE("", "a", "b"); // who does not answer
    CAPTURE(down);
    const Answers answers = [&](const Target& target) {
        asked.push_back(target.model);
        return says(target.model != down);
    };
    for (int i = 0; i < 20; ++i) {
        w.transport.push(status(500));
    }
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink, {}, answers));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().only_this == down.empty());
    CHECK(is_retryable(r.error()) == !down.empty()); // one that is down may be back
    CHECK(can_fail_over(r.error()));
    CHECK(asked ==
          (down == "a" ? std::vector<std::string>{"a"} : std::vector<std::string>{"a", "b"}));
    CHECK(w.transport.requests.size() == (down.empty() ? 20U : 10U)); // once more, with its tries
}

TEST_CASE("router: a request that goes through after all is no fault", "[provider][router]") {
    World w;
    auto router = w.router({{&w.first, "glm"}});
    for (int i = 0; i < 7; ++i) {
        w.transport.push(status(502));
    }
    w.transport.push_fixture("openrouter/text.sse");
    int asked = 0;
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink, {}, [&asked](const Target&) {
        ++asked;
        return says(true);
    }));
    REQUIRE(r.has_value());
    CHECK(asked == 1);
}

TEST_CASE("router: nobody is asked whether it answers while waiting can bring one back",
          "[provider][router]") {
    World w;
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(500));
    }
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(503));
    }
    int asked = 0;
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink, {}, [&asked](const Target&) {
        ++asked;
        return says(true);
    }));
    REQUIRE_FALSE(r.has_value());
    CHECK(is_retryable(r.error()));
    CHECK(asked == 0);
}

TEST_CASE("router: a fallback that fails for good is no reason to give up on who may be back",
          "[provider][router]") {
    // Failure first: with the first model down, the second one's refused key ended the call.
    const unsigned code = GENERATE(401U, 402U, 403U, 404U);
    CAPTURE(code);
    World w;
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(503));
    }
    w.transport.push(status(code));
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(is_retryable(r.error()));
    CHECK(r.error().status == 503);
    CHECK(r.error().provider == "zai");
    REQUIRE(r.error().no_help.size() == 1);
    CHECK(r.error().no_help[0].status == static_cast<int>(code));
    CHECK(r.error().no_help[0].model == "b");
}

TEST_CASE("router: when none can come back, the first one's error comes first",
          "[provider][router]") {
    World w;
    w.transport.push(response(401, R"({"error":{"message":"key revoked"}})"));
    w.transport.push(response(404, R"({"error":{"message":"no such model"}})"));
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 401);
    CHECK(describe(r.error()) == "zai/a: 401 — key revoked; openrouter/b: 404 — no such model");
    CHECK(w.transport.requests.size() == 2);
    CHECK(w.clock.sleeps.empty());
}

TEST_CASE("router: what every model refuses as it is ends the call, whoever is down",
          "[provider][router]") {
    const auto said =
        GENERATE(response(400, "bad"), response(403, R"({"error":{"code":"content_filter"}})"));
    World w;
    for (int i = 0; i < 5; ++i) {
        w.transport.push(status(503));
    }
    w.transport.push(said);
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == static_cast<int>(said.status));
    CHECK_FALSE(is_retryable(r.error()));
}

TEST_CASE("router: a model out of quota is parked for when its fallback fails for good",
          "[provider][router]") {
    World w;
    const auto back = w.clock.now() + std::chrono::hours{1};
    w.gauge.mark_exhausted("zai", "a", back);
    w.transport.push(status(401));
    w.transport.push_fixture("zai/text.sse");
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->provider == "zai");
    CHECK(w.listener.parks == std::vector<SystemTime>{back});
    CHECK(w.listener.parked.model == "zai/a");
    REQUIRE(w.listener.parked.no_help.size() == 1);
    CHECK(w.listener.parked.no_help[0].status == 401);
}

TEST_CASE("router: a switch to one that is of no use is told once, and again when it is",
          "[provider][router]") {
    World w;
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    RecordingSink sink;
    // The first one goes down, rests, and is asked as nobody else answers; its rest over, it is
    // asked first again, once; then it rests and the other is topped up.
    const std::vector<std::vector<unsigned>> rounds{{503, 503, 503, 503, 503, 402},
                                                    {402, 503, 503, 503, 503, 503},
                                                    {503, 402, 503, 503, 503, 503, 503},
                                                    {200}};
    for (std::size_t round = 0; round < rounds.size(); ++round) {
        CAPTURE(round);
        for (const auto code : rounds[round]) {
            w.transport.push(code == 200 ? fixture("openrouter/text.sse") : status(code));
        }
        CHECK(run(router.stream(hello(), sink)).has_value() == (round == 3));
        CHECK(w.transport.pending() == 0);
        CHECK(w.listener.failovers.size() == (round < 3 ? 1U : 2U));
    }
}

TEST_CASE("router: a switch is told from who is waited for, past a stand-in known to be of no use",
          "[provider][router]") {
    World w;
    Provider third{endpoint("third"), {.transport = w.transport}};
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}, {&third, "c"}});
    RecordingSink sink;
    const auto call = [&](bool first_is_asked) {
        w.listener.failovers.clear();
        for (int i = 0; i < (first_is_asked ? 5 : 0); ++i) {
            w.transport.push(status(503));
        }
        w.transport.push(status(402));
        w.transport.push_fixture("openrouter/text.sse");
        const auto r = run(router.stream(hello(), sink));
        REQUIRE(r.has_value());
        CHECK(r->provider == "third");
        return w.listener.failovers;
    };
    CHECK(call(true) == std::vector<std::string>{"503 → openrouter", "402 → third"});
    CHECK(call(false) == std::vector<std::string>{"503 → third"});
    CHECK(call(false).empty()); // told for as long as it is down
    w.gauge.mark_exhausted("zai", "a", w.clock.now() + std::chrono::hours{1});
    w.listener.skips.clear();
    CHECK(call(false).empty());
    CHECK(w.listener.skips == std::vector<std::string>{"a → c"});
}

TEST_CASE("router: the first one's own refusal is told at each switch", "[provider][router]") {
    World w;
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    RecordingSink sink;
    for (int i = 0; i < 2; ++i) {
        w.transport.push(status(401));
        w.transport.push_fixture("openrouter/text.sse");
        REQUIRE(run(router.stream(hello(), sink)).has_value());
    }
    CHECK(w.listener.failovers == std::vector<std::string>{"401 → openrouter", "401 → openrouter"});
}

TEST_CASE("router: a call that does not park says why nobody stands in", "[provider][router]") {
    World w;
    w.gauge.mark_exhausted("zai", "a", w.clock.now() + std::chrono::hours{1});
    w.transport.push(status(401));
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    auto request = hello();
    request.wait_out_outages = false;
    RecordingSink sink;
    const auto r = run(router.stream(request, sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().back_at);
    REQUIRE(r.error().no_help.size() == 1);
    CHECK(r.error().no_help[0].model == "b");
}

TEST_CASE("router: a request that breaks the first one is told from an outage past a refused key",
          "[provider][router]") {
    World w;
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 5; ++i) {
            w.transport.push(status(500));
        }
        w.transport.push(status(401));
    }
    std::vector<std::string> asked;
    RecordingSink sink;
    const auto r = run(router.stream(hello(), sink, {}, [&asked](const Target& target) {
        asked.push_back(target.model);
        return says(true);
    }));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().only_this);
    CHECK(r.error().status == 500);
    CHECK(asked == std::vector<std::string>{"a"});
    CHECK(r.error().no_help.size() == 1);
}

namespace {

// A gateway that has lost its upstream, and one that answers.
struct Hush {
    FakeClock clock;
    SilentTransport quiet{clock};
    FakeTransport other;
    FuelGauge gauge;
    RecordingListener listener;
    Provider first{endpoint("mar"), {.transport = quiet, .clock = &clock}};
    Provider second{endpoint("openrouter"), {.transport = other, .clock = &clock}};

    Router router(std::vector<Target> targets) {
        auto r = Router::create(std::move(targets),
                                {.clock = clock, .gauge = gauge, .listener = &listener});
        REQUIRE(r.has_value());
        return std::move(*r);
    }

    static Request long_one() {
        auto request = hello();
        request.max_tokens = 32'000; // 17.8 min at 30 tokens a second
        return request;
    }
};

using Minutes = std::vector<std::chrono::minutes>;

} // namespace

TEST_CASE("router: the next model is asked at once when a server only holds the line open",
          "[provider][router]") {
    // Failure first: the same one was asked five times, twice as patiently each time: 6.8 hours
    // before the fallback was.
    Hush w;
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    const auto ask = [&] {
        w.other.push_fixture("openrouter/text.sse");
        const auto r = run(router.stream(Hush::long_one(), sink));
        REQUIRE(r.has_value());
        return r->provider;
    };
    CHECK(ask() == "openrouter");
    CHECK(w.quiet.held == Minutes{std::chrono::minutes{18}});
    CHECK(w.clock.sleeps.empty());
    CHECK(w.listener.failovers == std::vector<std::string>{"0 → openrouter"});

    // Nor does each step after it cost another 18 minutes.
    CHECK(ask() == "openrouter");
    CHECK(ask() == "openrouter");
    CHECK(w.quiet.held.size() == 1);
    CHECK(w.listener.skips ==
          std::vector<std::string>(2, "glm → glm: nothing but keep-alives for 17 min"));

    // It is asked again after four times as long, and no more patiently: somebody else can answer.
    w.clock.advance(std::chrono::minutes{72});
    CHECK(ask() == "openrouter");
    CHECK(w.quiet.held == Minutes(2, std::chrono::minutes{18}));

    // Once it answers it comes first again.
    w.quiet.silent = 0;
    w.clock.advance(std::chrono::minutes{72});
    CHECK(ask() == "mar");
    CHECK(ask() == "mar");
}

TEST_CASE("router: with nobody else to ask, a silent server is asked once more, then waited for",
          "[provider][router]") {
    // Failure first: five times inside the call, 6.8 hours in which nobody was told.
    Hush w;
    auto router = w.router({{&w.first, "glm"}});
    RecordingSink sink;
    const auto ask = [&] { return run(router.stream(Hush::long_one(), sink)); };
    const auto r = ask();
    REQUIRE_FALSE(r.has_value());
    CHECK(is_retryable(r.error())); // whoever waits for an outage waits for this
    CHECK(w.quiet.held == Minutes{std::chrono::minutes{18}, std::chrono::minutes{36}});
    CHECK(w.listener.again == std::vector<std::string>{"nothing but keep-alives for 17 min"});

    // In the rounds of that wait once each, as patiently as the last time and no more.
    CHECK_FALSE(ask().has_value());
    CHECK_FALSE(ask().has_value());
    CHECK(w.quiet.held.size() == 4);
    CHECK(w.quiet.held.back() == std::chrono::minutes{36});
    CHECK(w.listener.again.size() == 1);
    CHECK(w.listener.skips.empty());

    // It is heard again: what comes later begins anew.
    w.quiet.silent = 0;
    CHECK(ask().has_value());
    w.quiet.silent = 1;
    w.quiet.held.clear();
    CHECK(ask().has_value());
    CHECK(w.quiet.held == Minutes{std::chrono::minutes{18}});
}

TEST_CASE("router: who only held the line open is asked when nobody else answers",
          "[provider][router]") {
    // Passed over for its silence, it must not be what ends or parks the call: it may be back.
    Hush w;
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    w.quiet.silent = 1;
    w.other.push_fixture("openrouter/text.sse");
    REQUIRE(run(router.stream(Hush::long_one(), sink)).has_value());

    const auto how = GENERATE("its key is refused", "it is out of quota", "it is down");
    CAPTURE(how);
    if (how == std::string_view{"its key is refused"}) {
        w.other.push(status(401));
    } else if (how == std::string_view{"it is out of quota"}) {
        w.gauge.mark_exhausted("openrouter", "glm", w.clock.now() + std::chrono::hours{5});
    } else {
        for (std::size_t i = 0; i <= Router::kBackoff.size(); ++i) {
            w.other.push(status(503));
        }
    }
    const auto r = run(router.stream(Hush::long_one(), sink));
    REQUIRE(r.has_value());
    CHECK(r->provider == "mar");
    CHECK(w.listener.parks.empty());
}

TEST_CASE("router: a server that falls silent in mid-reply is passed over by the next call",
          "[provider][router]") {
    // The caller asks again (is_cut_off), and would sit through the same silence six times.
    Hush w;
    auto router = w.router({{&w.first, "glm"}, {&w.second, "glm"}});
    RecordingSink sink;
    w.quiet.before = "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Hi\"}}]}\n\n";
    const auto cut = run(router.stream(Hush::long_one(), sink));
    REQUIRE_FALSE(cut.has_value());
    CHECK(is_cut_off(cut.error()));
    w.other.push_fixture("openrouter/text.sse");
    CHECK(run(router.stream(Hush::long_one(), sink)).has_value());
    CHECK(w.quiet.held.size() == 1);
    CHECK(w.listener.skips.size() == 1); // no other line said why another one answers
}

TEST_CASE("router: each target is asked for at most what its list allows", "[provider][router]") {
    World w;
    w.transport.push(status(401));
    w.transport.push(status(401));
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{.provider = &w.first, .model = "a", .max_output = 12'000},
                            {.provider = &w.second, .model = "b", .max_output = 8'000},
                            {.provider = &w.second, .model = "c"}});
    auto request = hello();
    request.max_tokens = 10'000;
    RecordingSink sink;
    REQUIRE(run(router.stream(request, sink)).has_value());
    REQUIRE(w.transport.requests.size() == 3);
    CHECK(w.transport.requests[0].body.contains(R"("max_tokens":10000)"));
    CHECK(w.transport.requests[1].body.contains(R"("max_tokens":8000)"));
    CHECK(w.transport.requests[2].body.contains(R"("max_tokens":10000)")); // not the one before's
}

namespace {

// A model that is down, and mostly one that stands in for it.
struct Down : World {
    Router chain;
    RecordingSink sink;

    explicit Down(std::size_t models = 2) : chain(router(first_of(models))) {}

    std::vector<Target> first_of(std::size_t models) {
        std::vector<Target> out{{&first, "a"}, {&second, "b"}};
        out.resize(models);
        return out;
    }

    // What one call sent, by who was asked ("zai zai openrouter"), and how long it waited.
    struct Call {
        std::string asked;
        milliseconds waited{0};
        std::expected<Message, Error> reply;
    };

    Call call(Request request = hello()) {
        transport.requests.clear();
        clock.sleeps.clear();
        Call out{.asked = {}, .waited = {}, .reply = run(chain.stream(std::move(request), sink))};
        for (const auto& sent : transport.requests) {
            out.asked += (out.asked.empty() ? "" : " ") +
                         std::string{sent.body.contains(R"("model":"a")") ? "a" : "b"};
        }
        out.waited = std::accumulate(clock.sleeps.begin(), clock.sleeps.end(), milliseconds{0});
        CHECK(transport.pending() == 0);
        return out;
    }

    void answer() { transport.push_fixture("openrouter/text.sse"); }

    void fail(lol::net::Response with, int times) {
        for (int i = 0; i < times; ++i) {
            transport.push(with);
        }
    }

    // The first call of an outage: the quick tries, then the fallback.
    void goes_down() {
        fail(status(503), 5);
        answer();
        CHECK(call().asked == "a a a a a b");
    }
};

} // namespace

TEST_CASE("router: while a model is down the next calls go straight to its fallback",
          "[provider][router]") {
    // Failure first: each call asked the dead one five times before, 15 s of a step: an hour of a
    // night of 200 steps.
    Down w;
    const auto how = GENERATE(0, 500, 503, 529);
    CAPTURE(how);
    for (int i = 0; i < 5; ++i) {
        if (how == 0) { // refused, or dropped
            w.transport.push(
                net_error(i % 2 == 0 ? lol::net::Code::connect : lol::net::Code::closed, "gone"));
        } else {
            w.transport.push(status(static_cast<unsigned>(how)));
        }
    }
    w.answer();
    const auto before = w.call();
    CHECK(before.asked == "a a a a a b");
    CHECK(before.waited == seconds{15});

    for (int i = 0; i < 5; ++i) {
        w.answer();
        const auto next = w.call();
        REQUIRE(next.reply.has_value());
        CHECK(next.reply->provider == "openrouter");
        CHECK(next.asked == "b");
        CHECK(next.waited == seconds{0});
    }
    CHECK(w.listener.failovers == std::vector<std::string>{std::format("{} → openrouter", how)});
    CHECK(w.listener.skips.empty()); // told once, not by every call
}

TEST_CASE("router: a model that is down is asked again after the gaps of an outage, once",
          "[provider][router]") {
    Down w;
    w.goes_down();
    for (const auto rest : {seconds{15},
                            seconds{30},
                            seconds{60},
                            seconds{120},
                            seconds{240},
                            seconds{300},
                            seconds{300}}) {
        CAPTURE(rest.count());
        w.clock.advance(rest - seconds{1});
        w.answer();
        CHECK(w.call().asked == "b");
        w.clock.advance(seconds{1});
        w.fail(status(503), 1);
        w.answer();
        const auto again = w.call();
        CHECK(again.asked == "a b"); // one try, no quick ones: somebody else can answer
        CHECK(again.waited == seconds{0});
    }
    CHECK(w.listener.failovers.size() == 1); // the same outage all the time

    w.clock.advance(std::chrono::minutes{5});
    w.answer();
    CHECK(w.call().asked == "a");
    w.answer();
    CHECK(w.call().asked == "a"); // it comes first again

    // The next outage begins anew, and is told.
    w.goes_down();
    CHECK(w.listener.failovers.size() == 2);
    w.clock.advance(seconds{15});
    w.answer();
    CHECK(w.call().asked == "a");
}

TEST_CASE("router: a model rests until its server says that it is back, an hour at the latest",
          "[provider][router]") {
    struct Case {
        const char* told;
        seconds rest;
    };

    const auto c =
        GENERATE(Case{"600", seconds{600}}, Case{"86000", seconds{3600}}, Case{"3", seconds{15}});
    CAPTURE(c.told);
    Down w;
    w.fail(response(503, "maintenance", {{"retry-after", c.told}}), c.rest == seconds{15} ? 5 : 1);
    w.answer();
    REQUIRE(w.call().reply.has_value());
    w.clock.advance(c.rest - seconds{1});
    w.answer();
    CHECK(w.call().asked == "b");
    w.clock.advance(seconds{1});
    w.answer();
    CHECK(w.call().asked == "a");
}

TEST_CASE("router: only who is down rests, not who refuses or is asked too often",
          "[provider][router]") {
    const auto code = GENERATE(401U, 403U, 404U, 408U, 429U);
    CAPTURE(code);
    Down w;
    for (int i = 0; i < 3; ++i) {
        const int tries = code == 408 || code == 429 ? 5 : 1;
        w.fail(status(code), tries);
        w.answer();
        CHECK(w.call().asked == (tries == 5 ? "a a a a a b" : "a b"));
    }
    CHECK(w.listener.failovers.size() == 3);
}

TEST_CASE("router: a model that refuses after its rest is back: its own rules hold again",
          "[provider][router]") {
    Down w;
    w.goes_down();
    w.clock.advance(seconds{15});
    w.fail(status(400), 1);
    CHECK(w.call().asked == "a");
    w.answer(); // the request put right
    CHECK(w.call().asked == "a");
}

TEST_CASE(
    "router: a call that is stopped as it asks a model after its rest leaves that to the next",
    "[provider][router]") {
    Down w;
    w.goes_down();
    w.clock.advance(seconds{15});
    w.transport.push(net_error(lol::net::Code::cancelled, "request cancelled"));
    const auto stopped = w.call();
    CHECK(stopped.asked == "a");
    REQUIRE_FALSE(stopped.reply.has_value());
    CHECK(stopped.reply.error().kind == ErrorKind::cancelled);
    w.answer();
    CHECK(w.call().asked == "a");
}

TEST_CASE("router: a model without a fallback does not rest", "[provider][router]") {
    Down w{1};
    for (int i = 0; i < 3; ++i) {
        w.fail(status(503), 5);
        const auto call = w.call();
        CHECK(call.asked == "a a a a a");
        CHECK(call.waited == seconds{15});
        CHECK(is_retryable(call.reply.error()));
    }
    CHECK(w.listener.failovers.empty());
    CHECK(w.listener.skips.empty());
}

TEST_CASE("router: who rests is asked when nobody else answers, with its quick tries",
          "[provider][router]") {
    Down w;
    w.goes_down();
    SECTION("the fallback goes down as well") {
        w.fail(status(503), 9);
        w.answer();
        const auto call = w.call();
        CHECK(call.asked == "b b b b b a a a a a");
        REQUIRE(call.reply.has_value());
        CHECK(w.listener.failovers == std::vector<std::string>{"503 → openrouter", "503 → zai"});
    }
    SECTION("its key is refused") {
        w.fail(status(401), 1);
        w.fail(status(503), 2);
        w.answer();
        CHECK(w.call().asked == "b a a a");
    }
    SECTION("it is out of quota") {
        w.gauge.mark_exhausted("openrouter", "b", w.clock.now() + std::chrono::hours{5});
        w.fail(status(503), 1);
        w.answer();
        CHECK(w.call().asked == "a a");
        CHECK(w.listener.parks.empty());
    }
    SECTION("its rest is over by then: what it is asked in vain counts, and the next begins") {
        w.clock.advance(seconds{10});
        w.fail(status(503), 5 + 5);
        CHECK(w.call().asked == "b b b b b a a a a a");
        w.clock.advance(seconds{29});
        w.answer();
        CHECK(w.call().asked == "b");
        w.clock.advance(seconds{1});
        w.answer();
        CHECK(w.call().asked == "a");
    }
    SECTION("both stay down: each has its quick tries in every round, and nothing new is told") {
        w.clock.advance(std::chrono::minutes{1});
        w.fail(status(503), 1 + 5 + 5);
        const auto call = w.call();
        CHECK(call.asked == "a b b b b b a a a a a");
        CHECK(is_retryable(call.reply.error()));
        w.clock.advance(std::chrono::minutes{1});
        w.fail(status(503), 2 + 5 + 5);
        CHECK(w.call().asked == "a b a a a a a b b b b b");
        CHECK(w.listener.failovers == std::vector<std::string>{"503 → openrouter"});
    }
}

TEST_CASE("router: a prompt too long for the fallback goes to the model that rests first",
          "[provider][router]") {
    // The loop shortens the conversation on this error, for good; the model that was down may be
    // back, and has the room.
    Down w;
    w.goes_down();
    w.transport.push(
        response(400,
                 R"({"error":{"message":"This model's maximum context length is 32768 tokens",)"
                 R"("code":"context_length_exceeded"}})"));
    SECTION("it is back") {
        w.answer();
        CHECK(w.call().asked == "b a");
    }
    SECTION("it is not") {
        w.fail(status(503), 5);
        const auto call = w.call();
        CHECK(call.asked == "b a a a a a");
        REQUIRE_FALSE(call.reply.has_value());
        CHECK(is_context_overflow(call.reply.error())); // no outage to wait for
    }
}

TEST_CASE("router: any other refusal of a request by the fallback ends the call",
          "[provider][router]") {
    Down w;
    w.goes_down();
    w.fail(status(400), 1);
    CHECK(w.call().asked == "b");
}

namespace {

// Holds each request to model "a" until the test lets it go; the others are answered at once.
class HeldTransport final : public Transport {
public:
    explicit HeldTransport(boost::asio::io_context& io) : gate_(io, std::chrono::hours{1}) {}

    std::vector<std::string> asked;
    unsigned status = 503;

    void let_go() { gate_.cancel(); }

    boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
    request(lol::net::Request /*request*/) override {
        co_return std::unexpected(net_error(lol::net::Code::connect, "unused"));
    }

    boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
    stream(lol::net::Request request, lol::net::OnChunk on_chunk) override {
        const bool held = request.body.contains(R"("model":"a")");
        asked.emplace_back(held ? "a" : "b");
        if (held) {
            boost::system::error_code ec;
            co_await gate_.async_wait(boost::asio::redirect_error(boost::asio::use_awaitable, ec));
            if (status != 200) {
                co_return response(status, "busy");
            }
        }
        (void)on_chunk(std::span<const char>(fixture("openrouter/text.sse").body));
        co_return response(200, "", {{"content-type", "text/event-stream"}});
    }

private:
    boost::asio::steady_timer gate_;
};

} // namespace

TEST_CASE(
    "router: of many agents one asks the model that was down, the others keep to its fallback",
    "[provider][router]") {
    constexpr std::size_t kAgents = 8;
    boost::asio::io_context io;
    HeldTransport transport{io};
    FakeClock clock;
    FuelGauge gauge;
    RecordingListener listener;
    Provider first{endpoint("zai"), {.transport = transport}};
    Provider second{endpoint("openrouter"), {.transport = transport}};
    auto router = Router::create({{&first, "a"}, {&second, "b"}},
                                 {.clock = clock, .gauge = gauge, .listener = &listener});
    REQUIRE(router.has_value());
    std::deque<RecordingSink> sinks;
    std::map<std::string, std::size_t> answered; // by provider
    const auto all_ask = [&] {
        transport.asked.clear();
        answered.clear();
        for (std::size_t agent = 0; agent < kAgents; ++agent) {
            boost::asio::co_spawn(
                io,
                router->stream(hello(), sinks.emplace_back()),
                [&](const std::exception_ptr& failed, const std::expected<Message, Error>& reply) {
                    CHECK_FALSE(failed);
                    ++answered[reply ? reply->provider : "nobody"];
                });
        }
    };
    const auto work = [&] { // as far as it goes without letting a held request go
        io.restart();
        while (io.poll() > 0) {
        }
    };
    const auto asked_first = [&] { return std::ranges::count(transport.asked, "a"); };

    const auto all_by_the_fallback = std::map<std::string, std::size_t>{{"openrouter", kAgents}};
    all_ask();
    work();
    for (std::size_t tries = 0; tries <= Router::kBackoff.size(); ++tries) { // the quick ones
        transport.let_go();
        work();
    }
    REQUIRE(answered == all_by_the_fallback);
    CHECK(listener.failovers ==
          std::vector<std::string>{"503 → openrouter"}); // one line, not eight

    // They found out together, which is one failure: it is asked again after 15 s and not later.
    clock.advance(seconds{15});
    all_ask();
    work();
    CHECK(asked_first() == 1);
    CHECK(answered["openrouter"] == kAgents - 1); // while that one still waits for its answer

    // A model may think for minutes before its first word, and a server that hangs says none.
    for (const auto later : {seconds{15}, seconds{3600}}) {
        clock.advance(later);
        all_ask();
        work();
        CHECK(asked_first() == 0);
        CHECK(answered == all_by_the_fallback);
    }
    transport.status = 200;
    transport.let_go();
    work();
    CHECK(answered["zai"] == 1);

    all_ask();
    work();
    CHECK(asked_first() == kAgents); // known to all
    transport.let_go();
    work();
    CHECK(answered["zai"] == kAgents);
}

TEST_CASE("router: a request that breaks a model which answers others does not put it to rest",
          "[provider][router]") {
    // A 500 to one agent, again and again, would keep the model from all the others.
    const auto code = GENERATE(500U, 503U); // by a 503's own word there is no room, for anybody
    CAPTURE(code);

    // Answers another agent's call while this one waits for its second try.
    class Busy final : public Clock {
    public:
        Busy(FakeClock& inner, std::function<void()> meanwhile)
            : inner_(inner), meanwhile_(std::move(meanwhile)) {}

        [[nodiscard]] SystemTime now() const override { return inner_.now(); }

        boost::asio::awaitable<bool> sleep_for(milliseconds duration) override {
            if (auto other = std::exchange(meanwhile_, {})) {
                inner_.advance(milliseconds{1});
                other();
            }
            co_return co_await inner_.sleep_for(duration);
        }

    private:
        FakeClock& inner_;
        std::function<void()> meanwhile_;
    };

    World w;
    std::optional<Router> router;
    RecordingSink sink;
    Busy clock{w.clock, [&] { CHECK(run(router->stream(hello(), sink)).has_value()); }};
    auto made = Router::create({{&w.first, "a"}, {&w.second, "b"}},
                               {.clock = clock, .gauge = w.gauge, .listener = &w.listener});
    REQUIRE(made.has_value());
    router.emplace(std::move(*made));
    w.transport.push(status(code));
    w.transport.push_fixture("openrouter/text.sse"); // the other agent's
    for (int i = 0; i < 4; ++i) {
        w.transport.push(status(code));
    }
    w.transport.push_fixture("openrouter/text.sse");
    REQUIRE(run(router->stream(hello(), sink)).has_value());

    w.transport.push_fixture("openrouter/text.sse");
    const auto next = run(router->stream(hello(), sink));
    REQUIRE(next.has_value());
    CHECK(next->provider == (code == 500 ? "zai" : "openrouter"));
}

TEST_CASE("router: who answers is told as the reply begins, a late switch to it as well",
          "[provider][router]") {
    // Failure first: the line that another model answers came behind what it had written.
    class Watching final : public EventSink {
    public:
        explicit Watching(const RecordingListener& listener) : listener_(listener) {}

        std::vector<std::string> known; // at the first output: the switches and who answers

        void on_event(const StreamEvent& event) override {
            if (is_output(event) && known.empty()) {
                known = listener_.failovers;
                known.insert(known.end(), listener_.answers.begin(), listener_.answers.end());
            }
        }

        void on_restart() override { ++restarts; }

        int restarts = 0;

    private:
        const RecordingListener& listener_;
    };

    Down w;
    w.goes_down();
    CHECK(w.listener.answers == std::vector<std::string>{"b"});
    w.listener.answers.clear();
    w.listener.failovers.clear();
    w.fail(status(503), 5); // the fallback, too; the first one is asked and is back
    w.answer();
    Watching sink{w.listener};
    REQUIRE(run(w.chain.stream(hello(), sink)).has_value());
    CHECK(sink.known == std::vector<std::string>{"503 → zai", "a"});
    CHECK(w.listener.answers.size() == 1);
}

TEST_CASE("router: an error inside a stream is no answer, a reply without output is one",
          "[provider][router]") {
    World w;
    auto router = w.router({{&w.first, "a"}, {&w.second, "b"}});
    RecordingSink sink;
    for (int i = 0; i < 5; ++i) {
        w.transport.push(
            response(200, "data: {\"error\":{\"code\":529,\"message\":\"full\"}}\n\n"));
    }
    w.transport.push(
        response(200,
                 "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
                 "data: [DONE]\n\n"));
    REQUIRE(run(router.stream(hello(), sink)).has_value());
    CHECK(w.listener.answers == std::vector<std::string>{"b"});
}
