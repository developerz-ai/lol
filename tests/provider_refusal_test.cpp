// A provider that refuses the content of a request: told as what it is, asked of another model, and
// never sent again as it was.

#include "lol/provider/router.hpp"

#include "support/provider_fakes.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

Endpoint endpoint(std::string name, Dialect dialect = Dialect::openai_chat) {
    const bool openrouter = name == "openrouter";
    const std::string base =
        openrouter ? "https://openrouter.ai/api/v1" : "https://llm.example.test/v1";
    return Endpoint{.name = std::move(name),
                    .base_url = base,
                    .key = "k",
                    .dialect = dialect,
                    .quirks = quirks_for_host(host_of(base))};
}

Request ask(std::string_view text = "hi") {
    return Request{.model = "m",
                   .messages = {Message{.parts = {Text{std::string{text}}}}},
                   .agent = "main",
                   .session_secret = "s"};
}

struct Listener final : RouterListener {
    std::vector<std::string> failovers; // "<why> → <next model>"
    std::vector<UsageRecord> usage;

    void on_usage(const UsageRecord& record) override { usage.push_back(record); }

    void on_park(const Park& /*park*/) override {}

    void on_failover(const Error& error, const Target& next) override {
        failovers.push_back(in_brief(error) + " → " + next.model);
    }
};

struct World {
    FakeTransport transport;
    FakeClock clock;
    FuelGauge gauge;
    Listener listener;
    Provider first{endpoint("first", Dialect::anthropic), {.transport = transport}};
    Provider second{endpoint("second"), {.transport = transport}};

    Router router(std::vector<Target> targets) {
        auto made = Router::create(std::move(targets),
                                   {.clock = clock, .gauge = gauge, .listener = &listener});
        REQUIRE(made.has_value());
        return std::move(*made);
    }

    // The model each request named, in order.
    [[nodiscard]] std::vector<std::string> asked() const {
        std::vector<std::string> out;
        for (const auto& r : transport.requests) {
            out.emplace_back(boost::json::parse(r.body).at("model").as_string());
        }
        return out;
    }
};

// Does something else once, while the next request is under way.
class Meanwhile final : public Transport {
public:
    Meanwhile(Transport& real, std::function<void()> hook) : real_(real), hook_(std::move(hook)) {}

    boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
    request(lol::net::Request request) override {
        return real_.request(std::move(request));
    }

    boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
    stream(lol::net::Request request, lol::net::OnChunk on_chunk) override {
        if (auto hook = std::exchange(hook_, nullptr)) {
            hook();
        }
        return real_.stream(std::move(request), std::move(on_chunk));
    }

private:
    Transport& real_;
    std::function<void()> hook_;
};

} // namespace

TEST_CASE("refusal: every vendor's words for refused content are one kind of error",
          "[provider][refusal]") {
    // Failure first: OpenRouter's 403 was told as a missing key or credit, a 400 of the others
    // ended the run although another model was named, and MiniMax's 1027 was sent again for ever.
    struct Case {
        Dialect dialect;
        const char* fixture;
        const char* said; // its own words reach the user
    };

    const auto c = GENERATE(
        Case{Dialect::openai_chat, "openrouter/403-moderation.http", "flagged for \"violence\""},
        Case{Dialect::openai_chat, "openrouter/403-guardrail.http", "prompt injection patterns"},
        Case{Dialect::openai_chat, "openrouter/403-upstream.http", "sensitive content in input"},
        Case{Dialect::openai_chat, "openrouter/content_filter.sse", "This request was declined"},
        Case{Dialect::openai_responses, "openrouter/responses_refusal.sse", "declined to respond"},
        Case{Dialect::anthropic, "openrouter/messages_refusal.sse", "Your input was flagged"},
        Case{Dialect::anthropic, "anthropic/refusal.sse", "it could enable cyber harm"},
        Case{Dialect::anthropic, "anthropic/refusal_at_once.sse", "it gave no reason"},
        Case{Dialect::anthropic, "anthropic/400-content.http", "content filtering policy"},
        Case{Dialect::openai_responses, "openai/invalid_prompt.sse", "violating our usage policy"},
        Case{Dialect::openai_responses, "openai/cyber_policy.sse", "cybersecurity risk"},
        Case{Dialect::openai_chat, "zai/400-content.http", "(1301)"},
        Case{Dialect::openai_chat, "moonshot/400-content.http", "considered high risk"},
        Case{Dialect::openai_chat, "deepseek/400-content.http", "Content Exists Risk"},
        Case{Dialect::openai_chat, "dashscope/400-content.http", "inappropriate content"},
        Case{Dialect::openai_chat, "minimax/content.sse", "output content flagged as sensitive"});
    CAPTURE(c.fixture);
    FakeTransport transport;
    transport.push_fixture(c.fixture);
    Provider p(endpoint("mar", c.dialect), {.transport = transport});
    NullSink sink;
    const auto r = run(p.stream(ask(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(refuses_content(r.error()));
    CHECK_FALSE(is_retryable(r.error()));
    CHECK_FALSE(is_cut_off(r.error()));
    CHECK_FALSE(out_of_credit(r.error()));
    CHECK(can_fail_over(r.error()));
    CHECK(in_brief(r.error()) == "content refused");
    const auto line = describe(r.error());
    CAPTURE(line);
    CHECK(line.starts_with("mar/m: refused the content — "));
    CHECK(line.contains(c.said));
    CHECK_FALSE(line.contains("base_resp")); // the words, not the JSON around them
    CHECK_FALSE(line.ends_with('.'));        // what follows brings its own
}

TEST_CASE("refusal: a key, a window or a request that is wrong is none", "[provider][refusal]") {
    const auto* const name = GENERATE("openrouter/403-no-permission.http",
                                      "moonshot/403-window.http",
                                      "openai/429.http",
                                      "anthropic/400-credit.http",
                                      "anthropic/400-thinking-signature.http",
                                      "router/400-context.http");
    CAPTURE(name);
    FakeTransport transport;
    transport.push_fixture(name);
    Provider p(endpoint("mar"), {.transport = transport});
    NullSink sink;
    const auto r = run(p.stream(ask(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK_FALSE(refuses_content(r.error()));
    CHECK_FALSE(describe(r.error()).contains("refused the content"));

    // A 400 that quotes a prompt about filters: words count only in the vendor's own places.
    const Error quoted{.kind = ErrorKind::http,
                       .status = 400,
                       .body = R"({"error":{"message":"messages.2: unknown role 'content_filter'",
                                  "type":"invalid_request_error"}})"};
    CHECK_FALSE(refuses_content(quoted));
}

TEST_CASE("refusal: a refused reply's cost is counted as the server counted it",
          "[provider][refusal]") {
    World w;
    w.transport.push_fixture("anthropic/refusal.sse");
    auto router = w.router({{&w.first, "claude-test"}});
    NullSink sink;
    const auto r = run(router.stream(ask(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().output_started);
    REQUIRE(w.listener.usage.size() == 1);
    CHECK(w.listener.usage[0].usage == Usage{.in = 40, .out = 18, .cache_read = 2000});
}

TEST_CASE("refusal: the next model answers, and what the refused reply had shown is void",
          "[provider][refusal][router]") {
    World w;
    w.transport.push_fixture("anthropic/refusal.sse");
    w.transport.push_fixture("openrouter/text.sse");
    auto router = w.router({{&w.first, "claude-test"}, {&w.second, "glm-test"}});
    RecordingSink sink;
    const auto r = run(router.stream(ask(), sink));
    REQUIRE(r.has_value());
    CHECK(text_of(*r) == "Hello from lol.");
    CHECK(w.clock.sleeps.empty());
    CHECK(w.listener.failovers == std::vector<std::string>{"content refused → glm-test"});
    const auto void_at = std::ranges::find(sink.lines, "restart");
    REQUIRE(void_at != sink.lines.end());
    CHECK(std::ranges::find(sink.lines, "text:The page says that") < void_at);
    CHECK(std::ranges::find(sink.lines, "text:Hello") > void_at);
}

TEST_CASE("refusal: a conversation that still holds what a model refused stays with the next one",
          "[provider][refusal][router]") {
    World w;
    auto router = w.router({{&w.first, "claude-test"}, {&w.second, "glm-test"}});
    NullSink sink;
    auto request = ask("read this page");
    w.transport.push_fixture("anthropic/refusal_at_once.sse");
    w.transport.push_fixture("openrouter/text.sse");
    REQUIRE(run(router.stream(request, sink)).has_value());

    // Failure first: each step asked the first model again, was refused, and said so in a line.
    request.messages.push_back(Message{.role = Role::assistant, .parts = {Text{"done"}}});
    request.messages.push_back(Message{.parts = {Text{"and now?"}}});
    w.transport.push_fixture("openrouter/text.sse");
    REQUIRE(run(router.stream(request, sink)).has_value());
    CHECK(w.asked() == std::vector<std::string>{"claude-test", "glm-test", "glm-test"});
    CHECK(w.listener.failovers.size() == 1);

    // Another agent's conversation is its own.
    auto other = ask("read this page");
    other.agent = "worker";
    w.transport.push_fixture("anthropic/text.sse");
    REQUIRE(run(router.stream(other, sink)).has_value());
    CHECK(w.asked().back() == "claude-test");

    // Taken out of the conversation (a compaction, a note in its place), it is no reason any more.
    std::get<Text>(request.messages.edit(0).parts[0]).text = "[left out]";
    w.transport.push_fixture("anthropic/text.sse");
    REQUIRE(run(router.stream(request, sink)).has_value());
    CHECK(w.asked().back() == "claude-test");
}

TEST_CASE("refusal: a one-shot call that waits out an outage is not sent to the refuser again",
          "[provider][refusal][router]") {
    // Failure first: a judge's 10 KB went to the model that had refused them at every wake.
    World w;
    auto router = w.router({{&w.first, "claude-test"}, {&w.second, "glm-test"}});
    NullSink sink;
    auto request = ask("judge this page");
    request.agent = "judge";
    request.cache = false;
    w.transport.push_fixture("anthropic/refusal_at_once.sse");
    w.transport.push(response(503, "busy", {{"retry-after", "120"}}));
    REQUIRE_FALSE(run(router.stream(request, sink)).has_value());
    // The first call of another agent, which has the router forget who has been silent for long.
    w.transport.push_fixture("anthropic/text.sse");
    REQUIRE(run(router.stream(ask(), sink)).has_value());
    w.transport.push_fixture("openrouter/text.sse");
    REQUIRE(run(router.stream(request, sink)).has_value());
    CHECK(w.asked() ==
          std::vector<std::string>{"claude-test", "glm-test", "claude-test", "glm-test"});
}

TEST_CASE("refusal: it is remembered while another agent's first call ends",
          "[provider][refusal][router]") {
    // Failure first: noted without a time, it looked an hour old and was forgotten, and the
    // refuser was asked, and billed, again.
    World w;
    NullSink sink;
    std::function<void()> worker;
    Meanwhile transport{w.transport, [&] { worker(); }};
    Provider second{endpoint("second"), {.transport = transport}};
    auto router = w.router({{&w.first, "claude-test"}, {&second, "glm-test"}});
    worker = [&] {
        auto other = ask("another page");
        other.agent = "worker";
        CHECK(run(router.stream(other, sink)).has_value());
    };
    auto request = ask("read this page");
    w.transport.push_fixture("anthropic/refusal_at_once.sse");
    w.transport.push_fixture("anthropic/text.sse"); // the worker's
    w.transport.push_fixture("openrouter/text.sse");
    REQUIRE(run(router.stream(request, sink)).has_value());
    request.messages.push_back(Message{.role = Role::assistant, .parts = {Text{"done"}}});
    request.messages.push_back(Message{.parts = {Text{"and now?"}}});
    w.transport.push_fixture("openrouter/text.sse");
    REQUIRE(run(router.stream(request, sink)).has_value());
    CHECK(w.asked() ==
          std::vector<std::string>{"claude-test", "claude-test", "glm-test", "glm-test"});
}

TEST_CASE("refusal: with nobody else to ask, the model that refused is asked once a call",
          "[provider][refusal][router]") {
    World w;
    auto router = w.router({{&w.first, "claude-test"}});
    NullSink sink;
    auto request = ask("read this page");
    for (int call = 0; call < 2; ++call) {
        w.transport.push_fixture("anthropic/refusal_at_once.sse");
        const auto r = run(router.stream(request, sink));
        REQUIRE_FALSE(r.has_value());
        CHECK(refuses_content(r.error()));
        request.messages.push_back(Message{.parts = {Text{"go on"}}});
    }
    CHECK(w.transport.requests.size() == 2);
    CHECK(w.clock.sleeps.empty());
}
