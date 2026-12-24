// What real servers answered lol on 2026-12-23, through OpenRouter: GPT-6 Luna in the Responses
// format, Kimi K3.1 Pro, MiniMax M3. The fixtures are those replies, scrubbed of ids.

#include "lol/provider/net_transport.hpp"
#include "lol/provider/provider.hpp"
#include "lol/provider/router.hpp"
#include "lol/provider/session_key.hpp"

#include "support/net_fakes.hpp"
#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <string>
#include <utility>
#include <vector>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

Endpoint openrouter() {
    return Endpoint{.name = "openrouter",
                    .base_url = "https://openrouter.ai/api/v1",
                    .key = "test-key",
                    .dialect = Dialect::openai_chat,
                    .quirks = quirks_for_host("openrouter.ai")};
}

Endpoint openai() {
    return Endpoint{.name = "openai",
                    .base_url = "https://api.openai.com/v1",
                    .key = "test-key",
                    .dialect = Dialect::openai_responses,
                    .quirks = quirks_for_host("api.openai.com")};
}

Request asking(std::string model) {
    return Request{.model = std::move(model),
                   .messages = {Message{.role = Role::user, .parts = {Text{"read a"}}}},
                   .max_tokens = 1000,
                   .agent = "main",
                   .session_secret = "s3cret"};
}

boost::json::value sent(const FakeTransport& transport, std::size_t i) {
    return boost::json::parse(transport.requests.at(i).body);
}

// The reply of one recorded stream, as the agent keeps it.
Message replayed(const Endpoint& endpoint, std::string_view recorded, std::string model) {
    FakeTransport transport;
    transport.push_fixture(recorded);
    Provider provider{endpoint, {.transport = transport}};
    RecordingSink sink;
    auto reply = run(provider.stream(asking(std::move(model)), sink));
    REQUIRE(reply.has_value());
    return std::move(*reply);
}

} // namespace

TEST_CASE("live: a subagent's cache key is one OpenAI takes", "[provider][live]") {
    // Failure first: 65 characters, so each subagent's first call was a 400, and the key was then
    // learned away for every agent of the model.
    const auto agent = GENERATE(
        "main", "judge", "pulse", "worker", "reviewer", "worker:src/lol/provider/openai_responses");
    CAPTURE(agent);
    CHECK(session_key("s3cret", "api.openai.com", agent).size() <= 64);

    FakeTransport transport; // refuses a longer one as OpenAI does (strict_wire.hpp)
    transport.push_fixture("openai/text.sse");
    Provider provider{openai(), {.transport = transport}};
    RecordingSink sink;
    auto request = asking("gpt-5.4"); // the last to be sent one key per agent
    request.agent = agent;
    REQUIRE(run(provider.stream(request, sink)).has_value());
    CHECK(transport.requests.size() == 1);
    CHECK(sent(transport, 0).as_object().contains("prompt_cache_key"));

    // The strict fake says what the server said.
    const auto refusal = fixture("openrouter/400-cache-key.http");
    CHECK(refusal.status == 400);
    CHECK(
        refusal.body.contains("Invalid 'prompt_cache_key': string too long. Expected a string "
                              "with maximum length 64, but got a string with length 65 instead."));
}

TEST_CASE("live: thinking off is said to a model that thinks by itself", "[provider][live]") {
    // Failure first: nothing was sent, and Kimi K2.6 thought at its dearest: the judge's second
    // try, made to think less, thought for 10,000 tokens more.
    auto request = asking("moonshotai/kimi-k2.6");
    const auto body = [&](const Endpoint& endpoint) {
        return boost::json::parse(encode(endpoint, request).body).as_object();
    };
    CHECK_FALSE(body(openrouter()).contains("reasoning")); // the list does not say it can think
    request.reasons = true;
    CHECK(body(openrouter()).at("reasoning") == boost::json::parse(R"({"effort":"none"})"));
    CHECK(body(openai()).at("reasoning") ==
          boost::json::parse(R"({"effort":"none","summary":"auto"})"));
    const auto at = [](std::string url, Dialect dialect = Dialect::openai_chat) {
        const auto host = host_of(url);
        return Endpoint{.name = "p",
                        .base_url = std::move(url),
                        .dialect = dialect,
                        .quirks = quirks_for_host(host)};
    };
    // No word for off in Kimi's own docs, nor behind a gateway: the least it has.
    CHECK(body(at("https://api.moonshot.ai/v1")).at("reasoning_effort") == "low");
    CHECK(body(at("https://llm.example.com/v1")).at("reasoning_effort") == "low");
    // z.ai and DeepSeek have a switch of their own, DashScope too.
    const auto zai = body(at("https://api.z.ai/api/paas/v4"));
    CHECK(zai.at("thinking").at("type") == "disabled");
    CHECK_FALSE(zai.contains("reasoning_effort"));
    CHECK(body(at("https://dashscope-intl.aliyuncs.com/v1")).at("enable_thinking") == false);
    CHECK_FALSE(body(at("http://localhost:8000/v1")).contains("reasoning_effort"));
}

TEST_CASE("live: a model that always thinks is asked for the least, and that is remembered",
          "[provider][live]") {
    const auto refusal = GENERATE(
        // OpenRouter, for MiniMax M3.1 Flash, Kimi K2.7 Code and GPT-5 Nano
        fixture("openrouter/400-reasoning-mandatory.http").body,
        // OpenAI, as its reasoning guide names the case (GPT-6 Astra)
        std::string{R"({"error":{"message":"Unsupported value: 'none' is not supported with the )"
                    R"('gpt-6-astra' model. Supported values are: 'low', 'medium', and 'high'.",)"
                    R"("type":"invalid_request_error","param":"reasoning.effort",)"
                    R"("code":"unsupported_value"}})"});
    CAPTURE(refusal);
    FakeTransport transport;
    transport.push(response(400, refusal));
    transport.push_fixture("openrouter/text.sse");
    transport.push_fixture("openrouter/text.sse");
    MemoryKv cache;
    FakeClock clock;
    RecordingSink sink;
    auto request = asking("minimax/minimax-m3.1-flash");
    request.reasons = true;
    {
        Provider provider{openrouter(), {.transport = transport, .cache = &cache, .clock = &clock}};
        REQUIRE(run(provider.stream(request, sink)).has_value());
    }
    Provider again{openrouter(), {.transport = transport, .cache = &cache, .clock = &clock}};
    REQUIRE(run(again.stream(request, sink)).has_value());
    REQUIRE(transport.requests.size() == 3);
    CHECK(sent(transport, 0).at("reasoning").at("effort") == "none");
    CHECK(sent(transport, 1).at("reasoning").at("effort") == "low");
    CHECK(sent(transport, 2).at("reasoning").at("effort") == "low"); // another lol, no 400
}

TEST_CASE("live: GPT's commentary goes back as commentary", "[provider][live]") {
    // Failure first: the phase was dropped, and a preamble without it is taken for the answer
    // (OpenAI's reasoning guide, "phase").
    const auto reply = replayed(openai(), "openrouter/responses_commentary.sse", "gpt-6-luna");
    CHECK(reply.usage.in == 3);
    CHECK(reply.usage.cache_write == 6472);
    CHECK(reply.usage.out == 259);
    REQUIRE(reply.parts.size() == 3);
    CHECK(std::get<Thinking>(reply.parts[0]).signature.contains("gAAAAsealed1"));
    CHECK(std::get<Text>(reply.parts[1]).phase == "commentary");
    const auto& call = std::get<ToolCall>(reply.parts[2]);
    CHECK(call.args.at("calls").as_array().size() == 4);

    const auto stored = parse_message(boost::json::serialize(to_json(reply)));
    REQUIRE(stored.has_value());
    CHECK(stored->parts == reply.parts); // a resume has it too

    auto request = asking("gpt-6-luna");
    request.messages.push_back(*stored);
    request.messages.push_back(
        Message{.role = Role::tool, .parts = {ToolResult{.call_id = call.id, .content = "data"}}});
    const auto input = [&] {
        return boost::json::parse(encode(openai(), request).body).at("input").as_array();
    };
    REQUIRE(input().size() == 5);
    CHECK(input()[1].at("type") == "reasoning");
    CHECK(input()[2].at("phase") == "commentary");
    request.messages.edit(1).provider = "other"; // another server's word for it
    CHECK_FALSE(input()[1].as_object().contains("phase"));
}

TEST_CASE("live: a text of another phase is a text of its own", "[provider][live]") {
    Assembler assembler;
    assembler.on_event(TextDelta{.text = "I will ", .phase = "commentary"});
    assembler.on_event(TextDelta{.text = "look.", .phase = "commentary"});
    assembler.on_event(TextDelta{.text = "Done.", .phase = "final_answer"});
    CHECK(assembler.take().parts ==
          std::vector<Part>{Text{"I will look.", "commentary"}, Text{"Done.", "final_answer"}});
}

TEST_CASE("live: a Responses reply cut at its limit says so", "[provider][live]") {
    const auto reply = replayed(openai(), "openrouter/responses_incomplete.sse", "gpt-6-luna");
    CHECK(reply.stop == StopReason::max_tokens);
    CHECK(text_of(reply) == "one, two, three, four, five, six, seven, eight, nine, ten");
    CHECK(reply.usage.out == 60);
}

TEST_CASE("live: Kimi's and MiniMax's reasoning, calls and bill", "[provider][live]") {
    struct Case {
        const char* recorded;
        const char* model;
        std::size_t calls;
        double cost;
        std::string_view thought;
    };

    const auto c = GENERATE(Case{"openrouter/kimi_tool_call.sse",
                                 "moonshotai/kimi-k3.1-pro",
                                 1,
                                 0.00711865,
                                 "I need respond"},
                            Case{"openrouter/minimax_parallel_calls.sse",
                                 "minimax/minimax-m3",
                                 2,
                                 0.00189111,
                                 "The user wants me to"});
    CAPTURE(c.model);
    const auto reply = replayed(openrouter(), c.recorded, c.model);
    CHECK(reply.stop == StopReason::tool_use);
    CHECK(must(reply.usage.cost_usd) == c.cost); // what OpenRouter billed, to the last digit
    REQUIRE(reply.parts.size() == 1 + c.calls);
    const auto& thinking = std::get<Thinking>(reply.parts[0]);
    CHECK(thinking.text.starts_with(c.thought));
    CHECK_FALSE(bound_to_prefix(thinking));

    auto request = asking(c.model);
    request.messages.push_back(reply);
    Message results{.role = Role::tool};
    for (std::size_t i = 1; i < reply.parts.size(); ++i) {
        const auto& call = std::get<ToolCall>(reply.parts[i]);
        CHECK(call.raw_args.empty()); // it parsed
        results.parts.emplace_back(ToolResult{.call_id = call.id, .content = "data"});
    }
    request.messages.push_back(results);
    const auto back = boost::json::parse(encode(openrouter(), request).body).at("messages").at(1);
    CHECK(back.at("reasoning_details").at(0).at("text").as_string() == thinking.text);
    CHECK(back.at("tool_calls").as_array().size() == c.calls);
}

TEST_CASE("thinking is bound to its prefix by its signature, not by being thinking",
          "[provider][live]") {
    CHECK_FALSE(bound_to_prefix(Thinking{.text = "plain"}));
    CHECK_FALSE(bound_to_prefix(Thinking{.signature = R"({"type":"reasoning","id":"rs_1"})"}));
    CHECK_FALSE(bound_to_prefix(
        Thinking{.signature = R"([{"type":"reasoning.text","text":"x","format":"unknown"}])"}));
    CHECK(bound_to_prefix(Thinking{.text = "x", .signature = "EqQBCgIYAhIM"})); // Claude's
    CHECK(bound_to_prefix(Thinking{.signature = "opaque", .redacted = true}));
    // A router's own seal over a GPT account's reasoning, or over plain text: neither is Claude's.
    CHECK_FALSE(bound_to_prefix(Thinking{.signature = "mrs1.c2VhbGVk.bWFj", .redacted = true}));
    CHECK_FALSE(bound_to_prefix(Thinking{.text = "x", .signature = "mar1:plain"}));
    CHECK(bound_to_prefix(Thinking{
        .signature =
            R"([{"type":"reasoning.text","text":"x","signature":"s","format":"anthropic-claude-v1"}])"}));
}

namespace {

namespace net_test = lol::test::net;

class Switches final : public RouterListener {
public:
    int failovers = 0;

    void on_failover(const Error& /*why*/, const Target& /*to*/) override { ++failovers; }

    void on_usage(const UsageRecord& /*record*/) override {}

    void on_park(SystemTime /*until*/) override {}
};

} // namespace

TEST_CASE("live: a step on a connection the server gave up goes out again, unseen",
          "[provider][router][live]") {
    // A tool ran for a while and the server closed the idle connection: the next POST meets a
    // closed socket. No byte of a reply came, so it is no failed try, and nobody waits.
    const auto recorded = fixture("openai/text.sse").body;
    std::atomic<int> seen{0};
    const net_test::FakeServer server([&](const net_test::Received&) {
        return ++seen == 2 ? net_test::Script{net_test::Close{}} : net_test::sse_script(recorded);
    });
    lol::net::HttpsClient client(lol::net::ClientOptions{.end_wait = std::chrono::minutes{1}});
    NetTransport transport(client);
    FakeClock clock;
    FuelGauge gauge;
    Switches listener;
    auto endpoint = openai();
    endpoint.base_url = server.url("/v1");
    Provider provider{endpoint, {.transport = transport}};
    Provider other{openrouter(), {.transport = transport}};
    auto router = Router::create({{&provider, "gpt-6-luna"}, {&other, "z-ai/glm-5.3"}},
                                 {.clock = clock, .gauge = gauge, .listener = &listener});
    REQUIRE(router.has_value());
    boost::asio::io_context ioc; // one for all: sockets are pooled per io_context
    RecordingSink sink;
    for (int step = 0; step < 3; ++step) {
        CAPTURE(step);
        const auto reply = net_test::run(ioc, router->stream(asking("gpt-6-luna"), sink));
        REQUIRE(reply.has_value());
        CHECK(text_of(*reply) == "Hello from lol.");
    }
    CHECK(server.requests().size() == 4); // the second step's, twice
    CHECK(client.stats().reused == 2);    // the second and the third step's
    CHECK(client.stats().connects == 2);
    CHECK(clock.sleeps.empty());
    CHECK(listener.failovers == 0);
    CHECK_FALSE(sink.has("restart"));
}
