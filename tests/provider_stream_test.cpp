// Provider::stream failure paths, quirk learning and fuel readings.

#include "lol/provider/provider.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

Endpoint chat_endpoint(std::string base = "https://llm.example.test/v1") {
    return Endpoint{.name = "compat",
                    .base_url = base,
                    .key = "k",
                    .dialect = Dialect::openai_chat,
                    .quirks = quirks_for_host(host_of(base))};
}

Request hello() {
    return Request{.model = "m", .messages = {Message{.parts = {Text{"hi"}}}}};
}

} // namespace

TEST_CASE("stream: no connection is a transport error before any output", "[provider][stream]") {
    FakeTransport transport;
    transport.push(net_error(lol::net::Code::connect, "refused"));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::transport);
    CHECK_FALSE(r.error().output_started);
    CHECK(is_retryable(r.error()));
    CHECK(r.error().provider == "compat");
    CHECK(r.error().model == "m");
    CHECK(sink.lines.empty());
}

TEST_CASE("stream: a response no retry can fix is never retried", "[provider][stream]") {
    for (const auto code : {lol::net::Code::bad_url,
                            lol::net::Code::redirect_refused,
                            lol::net::Code::too_many_redirects,
                            lol::net::Code::protocol,
                            lol::net::Code::too_large}) {
        FakeTransport transport;
        transport.push(net_error(code, "the same each time"));
        Provider p(chat_endpoint(), {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(hello(), sink));
        REQUIRE_FALSE(r.has_value());
        INFO(lol::net::to_string(code));
        CHECK(r.error().kind == ErrorKind::broken);
        CHECK_FALSE(is_retryable(r.error()));
        CHECK_FALSE(is_cut_off(r.error()));
    }
}

TEST_CASE("stream: cancellation is never retried", "[provider][stream]") {
    FakeTransport transport;
    transport.push(net_error(lol::net::Code::cancelled, "esc"));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::cancelled);
    CHECK_FALSE(is_retryable(r.error()));
    CHECK_FALSE(can_fail_over(r.error()));
}

TEST_CASE("stream: an HTTP error keeps status, body and headers", "[provider][stream]") {
    FakeTransport transport;
    transport.push_fixture("anthropic/429.http");
    Provider p(Endpoint{.name = "anthropic",
                        .base_url = "https://api.anthropic.com",
                        .key = "k",
                        .dialect = Dialect::anthropic},
               {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::http);
    CHECK(r.error().status == 429);
    CHECK(r.error().body.find("rate_limit_error") != std::string::npos);
    CHECK(lol::net::find_header(r.error().headers, "retry-after") == "3");
    CHECK(is_retryable(r.error()));
    const auto said = describe(r.error());
    CHECK(said.starts_with("anthropic/m: 429 http — "));
    CHECK(said.ends_with(" (rate_limit_error)"));
    CHECK_FALSE(said.contains('{'));
}

TEST_CASE("stream: an error event mid-stream after output cannot be retried",
          "[provider][stream]") {
    FakeTransport transport;
    transport.push(
        response(200,
                 "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Hel\"}}]}\n\n"
                 "data: {\"error\":{\"code\":502,\"message\":\"upstream died\"}}\n\n"
                 "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"never read\"}}]}\n\n"));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::stream);
    CHECK(r.error().status == 502);
    CHECK(r.error().output_started);
    CHECK_FALSE(is_retryable(r.error()));
    CHECK_FALSE(can_fail_over(r.error()));
    CHECK(sink.lines == std::vector<std::string>{"text:Hel", "error:502"});
}

TEST_CASE("stream: an error event before output is retryable", "[provider][stream]") {
    FakeTransport transport;
    transport.push_fixture("anthropic/error.sse");
    Provider p(Endpoint{.name = "a",
                        .base_url = "https://api.anthropic.com",
                        .key = "k",
                        .dialect = Dialect::anthropic},
               {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 529);
    CHECK(is_retryable(r.error()));
}

TEST_CASE("stream: a body that ends before a stop is truncated", "[provider][stream]") {
    FakeTransport transport;
    transport.push_fixture("vllm/truncated.sse");
    Provider p(chat_endpoint("http://localhost:8000/v1"), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::truncated);
    CHECK(r.error().output_started);
}

TEST_CASE("stream: a malformed event fails the turn instead of being skipped",
          "[provider][stream]") {
    FakeTransport transport;
    transport.push(response(200, "data: {\"choices\": [\n\n"));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::stream);
    CHECK(r.error().status == 0);
    CHECK(r.error().message == "malformed stream event");
}

TEST_CASE("stream: a 400 naming a parameter teaches a quirk, re-sends once, and is cached",
          "[provider][stream]") {
    FakeTransport transport;
    MemoryKv kv;
    transport.push_fixture("router/400-max-tokens.http");
    transport.push_fixture("vllm/text.sse");
    Provider p(chat_endpoint(), {.transport = transport, .cache = &kv});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    REQUIRE(transport.requests.size() == 2);
    CHECK(boost::json::parse(transport.requests[0].body).as_object().contains("max_tokens"));
    CHECK(boost::json::parse(transport.requests[1].body)
              .as_object()
              .contains("max_completion_tokens"));
    CHECK(p.endpoint().quirks.max_tokens_field == MaxTokensField::max_completion_tokens);
    REQUIRE(kv.values.contains("quirks:llm.example.test"));

    // A new Provider for the same host starts with what was learned.
    Provider again(chat_endpoint(), {.transport = transport, .cache = &kv});
    CHECK(again.endpoint().quirks.max_tokens_field == MaxTokensField::max_completion_tokens);
}

TEST_CASE("stream: behind a gateway, a 400 asking for reasoning_content gets it on the re-send",
          "[provider][stream]") {
    FakeTransport transport;
    MemoryKv kv;
    transport.push_fixture("router/400-reasoning-content.http");
    transport.push_fixture("deepseek/text.sse");
    Provider p(chat_endpoint(), {.transport = transport, .cache = &kv});
    Request request = hello();
    request.messages.push_back(
        Message{.role = Role::assistant,
                .parts = {Thinking{.text = "look first"}, ToolCall{.id = "call_1", .name = "read"}},
                .provider = "compat"});
    request.messages.push_back(
        Message{.role = Role::tool,
                .parts = {ToolResult{.call_id = "call_1", .content = "int main() {}"}}});
    RecordingSink sink;
    const auto r = run(p.stream(request, sink));
    REQUIRE(r.has_value());
    REQUIRE(transport.requests.size() == 2);
    const auto assistant = [&](std::size_t i) {
        return boost::json::parse(transport.requests[i].body).at("messages").at(1).as_object();
    };
    CHECK_FALSE(assistant(0).contains("reasoning_content"));
    CHECK(assistant(1).at("reasoning_content") == "look first");
    // A new Provider for the same host sends it at once.
    const Provider again(chat_endpoint(), {.transport = transport, .cache = &kv});
    CHECK(again.endpoint().quirks.replay_reasoning);
}

TEST_CASE("stream: a 400 that teaches nothing is returned at once", "[provider][stream]") {
    FakeTransport transport;
    transport.push_fixture("router/400-context.http");
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 400);
    CHECK(transport.requests.size() == 1);
    CHECK_FALSE(can_fail_over(r.error()));
}

TEST_CASE("stream: rate-limit headers on a success feed the fuel gauge", "[provider][stream]") {
    FakeTransport transport;
    FakeClock clock;
    FuelGauge gauge;
    auto ok = fixture("anthropic/text.sse");
    ok.headers.push_back({"anthropic-ratelimit-tokens-limit", "1000"});
    ok.headers.push_back({"anthropic-ratelimit-tokens-remaining", "820"});
    transport.push(std::move(ok));
    Provider p(Endpoint{.name = "a",
                        .base_url = "https://api.anthropic.com",
                        .key = "k",
                        .dialect = Dialect::anthropic},
               {.transport = transport, .gauge = &gauge, .clock = &clock});
    RecordingSink sink;
    REQUIRE(run(p.stream(hello(), sink)).has_value());
    const auto reading = gauge.reading("a");
    REQUIRE(reading.has_value());
    CHECK(must(reading).label == "82% left");
}

TEST_CASE("stream: request goes to the dialect's endpoint with streaming on",
          "[provider][stream]") {
    FakeTransport transport;
    transport.push_fixture("openai/text.sse");
    Provider p(Endpoint{.name = "openai",
                        .base_url = "https://api.openai.com/v1",
                        .key = "k",
                        .dialect = Dialect::openai_responses},
               {.transport = transport});
    RecordingSink sink;
    REQUIRE(run(p.stream(hello(), sink)).has_value());
    REQUIRE(transport.requests.size() == 1);
    CHECK(transport.requests[0].url == "https://api.openai.com/v1/responses");
    CHECK(lol::net::find_header(transport.requests[0].headers, "accept") == "text/event-stream");
    // A stale pooled connection that drops the call unanswered gets one fresh retry in net.
    CHECK(transport.requests[0].replay_unanswered);
}

TEST_CASE("stream: a key the provider echoes back never reaches the error", "[provider][stream]") {
    FakeTransport transport;
    transport.push(response(401, R"({"error":"invalid key sk-test-0123456789 for this route"})"));
    auto ep = chat_endpoint();
    ep.key = "sk-test-0123456789";
    Provider p(ep, {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().body.find("sk-test") == std::string::npos);
    CHECK(describe(r.error()).find("[redacted]") != std::string::npos);
    CHECK(redact("aaa", "a") == "aaa"); // too short to be a key
}

TEST_CASE("describe: the provider's own message and code, not its JSON", "[provider][error]") {
    struct Case {
        const char* body;
        const char* want;
    };

    const auto c = GENERATE(
        Case{R"({"type":"error","error":{"type":"billing_error","message":"out of credits"}})",
             "out of credits (billing_error)"},
        Case{R"({"error":{"message":"no such model","type":"invalid_request_error",)"
             R"("code":"model_not_found"}})",
             "no such model (model_not_found)"},
        Case{R"({"error":"bad key"})", "bad key"},
        Case{R"({"error":{"code":1113,"message":"balance"}})", "balance (1113)"},
        Case{R"({"error":{"code":402,"message":"pay"}})", "pay"}, // the status, said already
        Case{R"([{"error":{"code":402,"message":"quota","status":"RESOURCE_EXHAUSTED"}}])",
             "quota (RESOURCE_EXHAUSTED)"},
        Case{R"({"type":"response.failed","response":{"error":{"code":"server_error",)"
             R"("message":"boom"}}})",
             "boom (server_error)"},
        Case{R"({"detail":"not found"})", "not found"},
        Case{R"({"error":{"message":"Provider returned error","code":402,"metadata":)"
             R"({"raw":"{\"error\":{\"message\":\"too long\"}}"}}})",
             "Provider returned error: too long"},
        Case{"upstream\n  down", "upstream down"},
        Case{R"({"unknown":true})", R"({"unknown":true})"}, // nothing recognised: as it is
        Case{R"({"error":{"message":"a\u001b[2J\u0007b\u009bc\r\nd"}})", "a [2J b c d"});
    const Error e{.kind = ErrorKind::http, .status = 402, .body = c.body};
    CHECK(describe(e) == std::string{"402 http — "} + c.want);
}

TEST_CASE("describe: a long message is cut at a character, its code kept", "[provider][error]") {
    std::string text;
    for (int i = 0; i < 200; ++i) {
        text += "é";
    }
    const auto said =
        describe(Error{.kind = ErrorKind::http,
                       .status = 500,
                       .body = R"({"error":{"message":"x)" + text + R"(","code":"too_long"}})"});
    CHECK(said.ends_with("é… (too_long)"));
    CHECK(said.size() < 350);
}

TEST_CASE("stream: an escaped key inside an upstream's raw text is not spelled out",
          "[provider][error]") {
    FakeTransport transport;
    transport.push(
        response(400,
                 R"({"error":{"message":"Provider returned error","metadata":)"
                 R"({"raw":"{\"error\":{\"message\":\"key sk\\u002dtest-0123456789\"}}"}}})"));
    auto ep = chat_endpoint();
    ep.key = "sk-test-0123456789";
    Provider p(ep, {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK_FALSE(describe(r.error()).contains("sk-test-0123456789"));
}

TEST_CASE("stream: a key escaped in the error's own message or code stays hidden",
          "[provider][error]") {
    for (const auto* body :
         {R"({"error":{"message":"invalid key AbCdEf\/GhIjKlMn0123","code":401}})",
          R"({"error":{"message":"invalid key","code":"AbCdEf\/GhIjKlMn0123"}})",
          R"({"error":{"message":"invalid key Ab\u0043dEf/GhIjKlMn0123"}})"}) {
        CAPTURE(body);
        FakeTransport transport;
        transport.push(response(401, body));
        auto ep = chat_endpoint();
        ep.key = "AbCdEf/GhIjKlMn0123";
        Provider p(ep, {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(hello(), sink));
        REQUIRE_FALSE(r.has_value());
        const auto said = describe(r.error());
        CHECK_FALSE(said.contains("AbCdEf/GhIjKlMn0123"));
        CHECK_FALSE(said.contains("GhIjKlMn0123")); // not in an escaped form either
        CHECK(said.contains("[redacted]"));
    }
}

TEST_CASE("stream: a key with a slash, escaped as \\/ in an upstream's raw text, stays hidden",
          "[provider][error]") {
    FakeTransport transport;
    transport.push(
        response(401,
                 R"({"error":{"message":"Provider returned error","code":401,"metadata":)"
                 R"({"raw":"{\"error\":{\"message\":\"invalid key AbCdEf\\/GhIjKlMn0123\"}}"}}})"));
    auto ep = chat_endpoint();
    ep.key = "AbCdEf/GhIjKlMn0123";
    Provider p(ep, {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK_FALSE(describe(r.error()).contains("AbCdEf/GhIjKlMn0123"));
}

TEST_CASE("stream: a key is never sent over plain http to a remote host", "[provider][stream]") {
    FakeTransport transport;
    Provider p(chat_endpoint("http://llm.example.test/v1"), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::config);
    CHECK(transport.requests.empty());
}

TEST_CASE("stream: a turn that outgrows its byte budget is stopped", "[provider][stream][slow]") {
    FakeTransport transport;
    transport.chunk_size = std::size_t{1} << 20U;
    const std::string piece(std::size_t{60} << 10U, 'x');
    const std::string event =
        R"(data: {"choices":[{"index":0,"delta":{"content":")" + piece + "\"}}]}\n\n";
    std::string body;
    constexpr std::size_t kEvents = 600; // ~35 MiB, over the 32 MiB budget
    body.reserve(event.size() * kEvents);
    for (std::size_t i = 0; i < kEvents; ++i) {
        body += event;
    }
    transport.push(response(200, std::move(body)));
    Provider p(chat_endpoint(), {.transport = transport});
    NullSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::stream);
    CHECK(r.error().message == "turn output over 32 MiB");
    CHECK(r.error().output_started);
}

TEST_CASE("stream: an error event echoing the key reaches the caller redacted",
          "[provider][stream]") {
    FakeTransport transport;
    transport.push(response(
        200, "data: {\"error\":{\"code\":401,\"message\":\"bad key sk-test-0123456789\"}}\n\n"));
    auto ep = chat_endpoint();
    ep.key = "sk-test-0123456789";
    Provider p(ep, {.transport = transport});

    struct ErrorBodies final : EventSink {
        std::vector<std::string> bodies;

        void on_event(const StreamEvent& event) override {
            if (const auto* e = std::get_if<ProviderError>(&event)) {
                bodies.emplace_back(e->body);
            }
        }
    } sink;

    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    REQUIRE(sink.bodies.size() == 1);
    CHECK(sink.bodies[0].find("sk-test") == std::string::npos);
    CHECK(sink.bodies[0].find("[redacted]") != std::string::npos);
    CHECK(r.error().body.find("sk-test") == std::string::npos);
}

TEST_CASE("stream: an error keeps only the headers retries and quotas read", "[provider][stream]") {
    FakeTransport transport;
    auto r401 = response(401, "{}");
    r401.headers = {{"retry-after", "1"}, {"x-echo", "sk-test-0123456789"}};
    transport.push(std::move(r401));
    auto ep = chat_endpoint();
    ep.key = "sk-test-0123456789";
    Provider p(ep, {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    REQUIRE(r.error().headers.size() == 1);
    CHECK(r.error().headers[0].name == "retry-after");
}
