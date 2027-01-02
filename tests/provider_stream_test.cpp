// Provider::stream failure paths, quirk learning and fuel readings.

#include "lol/provider/catalog.hpp"
#include "lol/provider/provider.hpp"

#include "support/platform.hpp"
#include "support/provider_fakes.hpp"
#include "support/sanitized.hpp"
#include <unistd.h>

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
    CHECK(said.starts_with("anthropic/m: 429 — "));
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

namespace {

// A recorded reply with one of its events broken on the way: the first one that holds `in`.
std::string broken(std::string_view recorded, std::string_view in) {
    auto body = fixture(recorded).body;
    const auto at = body.find(in);
    REQUIRE(at != std::string::npos);
    const auto data = body.rfind("data: ", at);
    const auto end = body.find('\n', at);
    body.replace(data, end - data, "data: {\"id\":\"c1\",\"cho");
    return body;
}

struct Dialected {
    Dialect dialect;
    std::string_view recorded;
    std::string_view in_the_middle; // behind some text
};

constexpr std::array<Dialected, 3> kDialected{
    {{Dialect::anthropic, "anthropic/text.sse", "\"content_block_stop\""},
     {Dialect::openai_chat, "openrouter/text.sse", "finish_reason\":\"stop"},
     {Dialect::openai_responses, "openai/text.sse", "\"response.output_text.done\""}}};

std::expected<Message, Error> reply_to(Dialect dialect, std::string body, RecordingSink& sink) {
    FakeTransport transport;
    transport.push(response(200, std::move(body), {{"content-type", "text/event-stream"}}));
    auto at = chat_endpoint();
    at.dialect = dialect;
    Provider p(at, {.transport = transport});
    return run(p.stream(hello(), sink));
}

} // namespace

TEST_CASE("stream: an event that is broken in the middle of a reply is a reply cut off",
          "[provider][stream]") {
    // Failure first: one broken line of a proxy ended a whole run, "malformed stream event", where
    // a dropped connection at the same place is asked again.
    for (const auto& [dialect, recorded, middle] : kDialected) {
        CAPTURE(to_string(dialect));
        RecordingSink sink;
        const auto r = reply_to(dialect, broken(recorded, middle), sink);
        REQUIRE_FALSE(r.has_value());
        CHECK(is_cut_off(r.error())); // asked again, a few times at most
        CHECK_FALSE(is_retryable(r.error()));
        CHECK(r.error().message == "malformed stream event");
        CHECK(r.error().at_most.out > 0); // billed like any reply that was lost
        CHECK(
            std::ranges::any_of(sink.lines, [](const auto& l) { return l.starts_with("text:"); }));
    }
}

TEST_CASE("stream: an event that is broken behind the end of a reply costs nothing of it",
          "[provider][stream]") {
    // In Chat's format alone something follows the end: the usage.
    RecordingSink sink;
    const auto r = reply_to(Dialect::openai_chat, broken("openrouter/text.sse", "\"usage\""), sink);
    REQUIRE(r.has_value());
    CHECK(r->stop == StopReason::end_turn);
    CHECK(std::ranges::none_of(sink.lines, [](const auto& l) { return l.starts_with("error:"); }));
}

TEST_CASE("stream: a server that sends nothing but garbage gets no second try",
          "[provider][stream]") {
    for (const auto& each : kDialected) {
        CAPTURE(to_string(each.dialect));
        RecordingSink sink;
        const auto r =
            reply_to(each.dialect, "data: <html>\n\ndata: busy\n\ndata: later\n\n", sink);
        REQUIRE_FALSE(r.has_value());
        CHECK_FALSE(is_cut_off(r.error()));
        CHECK_FALSE(is_retryable(r.error()));
        CHECK(describe(r.error()).contains("malformed stream event"));
        CHECK(describe(r.error()).contains("<html>")); // in its own words
    }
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
    CHECK(p.quirks_for("m").max_tokens_field == MaxTokensField::max_completion_tokens);
    CHECK(p.endpoint().quirks.max_tokens_field == MaxTokensField::max_tokens); // the host's stay
    REQUIRE(kv.values.contains("quirks:v4:llm.example.test:m"));

    // A new Provider for the same host starts with what was learned, for that model only.
    Provider again(chat_endpoint(), {.transport = transport, .cache = &kv});
    CHECK(again.quirks_for("m").max_tokens_field == MaxTokensField::max_completion_tokens);
    CHECK(again.quirks_for("other").max_tokens_field == MaxTokensField::max_tokens);
}

TEST_CASE("stream: a refusal to stop thinking teaches that alone, not to say nothing of thinking",
          "[provider][stream]") {
    // Failure first: one pulse, which asks for no thinking, switched every word about it off for a
    // week, and the whole run then thought at the model's own level, the dearest.
    struct Case {
        const char* base;
        const char* model;
        const char* fixture;
    };

    const auto c =
        GENERATE(Case{"https://api.z.ai/api/paas/v4", "glm-6", "zai/400-always-thinks.http"},
                 Case{"https://dashscope-intl.aliyuncs.com/compatible-mode/v1",
                      "glm-6",
                      "dashscope/400-always-thinks.http"});
    CAPTURE(c.base);
    FakeTransport transport;
    transport.push_fixture(c.fixture);
    transport.push_fixture("vllm/text.sse");
    transport.push_fixture("vllm/text.sse");
    Provider p({.name = "p",
                .base_url = c.base,
                .key = "k",
                .dialect = Dialect::openai_chat,
                .quirks = quirks_for_host(host_of(c.base))},
               {.transport = transport});
    auto request = hello();
    request.model = c.model;
    request.reasons = true;
    RecordingSink sink;
    REQUIRE(run(p.stream(request, sink)).has_value());
    REQUIRE(transport.requests.size() == 2);
    const auto thinks = [&](std::size_t i) {
        const auto body = boost::json::parse(transport.requests.at(i).body).as_object();
        const auto* object = body.if_contains("thinking");
        const auto* flag = body.if_contains("enable_thinking");
        return object != nullptr ? object->at("type") == "enabled"
                                 : flag != nullptr && flag->as_bool();
    };
    CHECK_FALSE(thinks(0));
    CHECK(thinks(1));
    request.reasoning = Reasoning::high;
    REQUIRE(run(p.stream(request, sink)).has_value());
    CHECK(thinks(2));
}

TEST_CASE("stream: a request as large as one its host did not take is not sent again with pictures",
          "[provider][stream]") {
    FakeTransport transport;
    transport.push_fixture("anthropic/413-too-many-bytes.http");
    for (int i = 0; i < 2; ++i) {
        transport.push_fixture("anthropic/text.sse");
    }
    Provider p({.name = "anthropic",
                .base_url = "https://api.anthropic.com",
                .key = "k",
                .dialect = Dialect::anthropic},
               {.transport = transport});
    const auto with = [](int pictures) {
        auto request = hello();
        for (int i = 0; i < pictures; ++i) {
            request.messages.edit(0).parts.emplace_back(
                Image{.media_type = "image/png", .base64 = std::string(4000, 'A')});
        }
        return request;
    };
    RecordingSink sink;
    const auto refused = run(p.stream(with(9), sink));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().status == 413);
    CHECK(run(p.stream(with(4), sink)).has_value());
    CHECK(transport.requests.size() == 2);
    // Failure first: 36 MB went out again at each ninth picture, to be refused again.
    const auto again = run(p.stream(with(10), sink));
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().status == 413);
    CHECK(transport.requests.size() == 2);
    // Words alone are always asked about: nothing else can make such a request shorter here, and
    // the host may have been told to take more since.
    auto words = hello();
    words.messages.edit(0).parts.emplace_back(Text{std::string(50'000, 'x')});
    CHECK(run(p.stream(words, sink)).has_value());
    CHECK(transport.requests.size() == 3);
}

TEST_CASE("stream: an effort field that is refused with its value echoed is off by the third try",
          "[provider][stream]") {
    FakeTransport transport;
    for (const auto* level : {"medium", "high"}) {
        transport.push(response(
            400,
            std::format(
                R"json({{"error":{{"message":"Unknown parameter: reasoning_effort ({})"}}}})json",
                level)));
    }
    transport.push_fixture("vllm/text.sse");
    Provider p(chat_endpoint(), {.transport = transport});
    auto request = hello();
    request.reasoning = Reasoning::medium;
    RecordingSink sink;
    REQUIRE(run(p.stream(request, sink)).has_value());
    REQUIRE(transport.requests.size() == 3);
    CHECK_FALSE(transport.requests[2].body.contains("reasoning_effort"));
}

TEST_CASE("stream: what a 400 taught is forgotten after a week", "[provider][stream]") {
    FakeTransport transport;
    MemoryKv kv;
    FakeClock clock;
    transport.push_fixture("router/400-max-tokens.http");
    transport.push_fixture("vllm/text.sse");
    Provider p(chat_endpoint(), {.transport = transport, .cache = &kv, .clock = &clock});
    RecordingSink sink;
    REQUIRE(run(p.stream(hello(), sink)).has_value());

    clock.advance(std::chrono::hours{24 * 6});
    Provider within(chat_endpoint(), {.transport = transport, .cache = &kv, .clock = &clock});
    CHECK(within.quirks_for("m").max_tokens_field == MaxTokensField::max_completion_tokens);
    clock.advance(std::chrono::hours{24 * 2});
    Provider after(chat_endpoint(), {.transport = transport, .cache = &kv, .clock = &clock});
    CHECK(after.quirks_for("m").max_tokens_field == MaxTokensField::max_tokens);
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
    Provider again(chat_endpoint(), {.transport = transport, .cache = &kv});
    CHECK(again.quirks_for("m").replay_reasoning);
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
    CHECK(describe(e) == std::string{"402 — "} + c.want);
}

TEST_CASE("describe: no slash without a model, no kind where the server says more",
          "[provider][error]") {
    CHECK(describe(Error{.kind = ErrorKind::http,
                         .status = 401,
                         .message = "the key was refused",
                         .provider = "env.anthropic"}) == "env.anthropic: 401 the key was refused");
    CHECK(describe(Error{.kind = ErrorKind::http,
                         .status = 402,
                         .body = R"({"error":{"message":"Your credit balance is too low"}})",
                         .provider = "work",
                         .model = "m"}) == "work/m: 402 — Your credit balance is too low");
    CHECK(describe(Error{.kind = ErrorKind::http, .status = 503}) == "503 http");
    CHECK(describe(Error{.kind = ErrorKind::truncated}) == "truncated");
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

TEST_CASE("describe: a long message is cut through no key of a known kind", "[provider][error]") {
    // Failure first: it was cut at 300 bytes, and the start of a key there was a key to nobody.
    const std::string_view key = "sk-ant-"
                                 "api03-abcDEF123456ghiJKL7890";
    for (std::size_t before = 299 - key.size(); before < 300; before += 4) {
        CAPTURE(before);
        const auto said = describe(
            Error{.kind = ErrorKind::http,
                  .status = 400,
                  .body = std::format("{}/{}/{}", std::string(before, '.'), key, "and more")});
        CHECK_FALSE(said.contains("sk-a"));
    }
}

TEST_CASE("stream: what a page in place of a stream says cannot move the cursor",
          "[provider][error]") {
    // Failure first: a captive portal's `ESC[2J` cleared the terminal lol -p writes to.
    FakeTransport transport;
    transport.push(response(200, "\x1b[2J\x1b]0;title\x07Please\tlog in\xC2\x9B\x31m\n<p>"));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().message.ends_with(": [2J ]0;title Please log in 1m"));
}

TEST_CASE("stream: a page in place of a stream is quoted without a part of the key",
          "[provider][error]") {
    // Failure first: its first line was cut at 200 bytes before the key was looked for.
    for (std::size_t before = 170; before < 200; before += 5) {
        CAPTURE(before);
        FakeTransport transport;
        transport.push(response(200, std::string(before, '.') + "/plain-key-0123456789/x\n<p>"));
        auto ep = chat_endpoint();
        ep.key = "plain-key-0123456789";
        Provider p(ep, {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(hello(), sink));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().message.contains("the reply is no event stream"));
        CHECK_FALSE(r.error().message.contains("plain-k"));
    }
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

TEST_CASE("stream: a server without a key on one's own network is asked in clear text",
          "[provider][stream]") {
    FakeTransport transport;
    transport.push_fixture("openrouter/text.sse");
    auto at = chat_endpoint("http://192.168.1.20:11434/v1");
    at.key.clear();
    Provider p(at, {.transport = transport});
    RecordingSink sink;
    REQUIRE(run(p.stream(hello(), sink)).has_value());
    REQUIRE(transport.requests.size() == 1);
    CHECK(transport.requests[0].url == "http://192.168.1.20:11434/v1/chat/completions");
    CHECK_FALSE(lol::net::find_header(transport.requests[0].headers, "authorization"));

    p.set_key("k"); // it has one from now on
    REQUIRE_FALSE(run(p.stream(hello(), sink)).has_value());
    CHECK(transport.requests.size() == 1);
}

TEST_CASE("stream: a turn that outgrows its byte budget is stopped", "[provider][stream][slow]") {
    FakeTransport transport;
    transport.chunk_size = std::size_t{1} << 20U;
    // What no count of tokens sees: calls without arguments, their ids 60 KiB long.
    const std::string id(std::size_t{60} << 10U, 'x');
    std::string body;
    constexpr std::size_t kEvents = 600; // ~35 MiB, over the 32 MiB budget
    body.reserve((id.size() + 256) * kEvents);
    for (std::size_t i = 0; i < kEvents; ++i) {
        body +=
            std::format(R"(data: {{"choices":[{{"index":0,"delta":{{"tool_calls":[{{"index":{0},)"
                        R"("id":"{1}{0}","function":{{"name":"read"}}}}]}}}}]}})"
                        "\n\n",
                        i,
                        id);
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

TEST_CASE("stream: an in-stream error type maps onto the status the router decides by",
          "[provider][stream]") {
    struct Case {
        Dialect dialect;
        const char* fixture;
        int status;
        bool retryable;
        bool fails_over;
    };

    const auto c = GENERATE(
        // Before: an unknown type was a 500, retried four times and waited out for an hour.
        Case{Dialect::anthropic, "anthropic/unknown_error.sse", 400, false, false},
        Case{Dialect::anthropic, "anthropic/not_found.sse", 404, false, true},
        Case{Dialect::anthropic, "anthropic/billing.sse", 402, false, true},
        Case{Dialect::anthropic, "anthropic/request_too_large.sse", 413, false, false},
        Case{Dialect::anthropic, "anthropic/overflow.sse", 400, false, false},
        Case{Dialect::anthropic, "anthropic/error.sse", 529, true, true},
        Case{Dialect::openai_chat, "openrouter/overflow.sse", 413, false, false},
        Case{Dialect::openai_chat, "openrouter/error.sse", 502, true, true},
        Case{Dialect::openai_responses, "openai/context_length.sse", 413, false, false},
        Case{Dialect::openai_responses, "openai/insufficient_quota.sse", 402, false, true},
        Case{Dialect::openai_responses, "openai/error_wrapped.sse", 402, false, true},
        // Before: `server_error`, waited out as an outage without end.
        Case{Dialect::openai_responses, "openrouter/responses_refused_key.sse", 401, false, true},
        Case{Dialect::openai_responses, "openrouter/responses_no_credit.sse", 402, false, true},
        Case{Dialect::openai_responses, "openai/error.sse", 500, true, true});
    CAPTURE(c.fixture);
    FakeTransport transport;
    transport.push_fixture(c.fixture);
    Provider p(Endpoint{.name = "p",
                        .base_url = "https://llm.example.test/v1",
                        .key = "k",
                        .dialect = c.dialect},
               {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::stream);
    CHECK(r.error().status == c.status);
    CHECK(is_retryable(r.error()) == c.retryable);
    CHECK(can_fail_over(r.error()) == c.fails_over);
    CHECK(transport.requests.size() == 1);
    // The provider's own words reach the user, not just "error event in stream".
    CHECK_FALSE(describe(r.error()).ends_with("error event in stream"));
}

TEST_CASE("stream: an error is heard in whatever shape a server says it", "[provider][stream]") {
    // Failure first: each of these was passed over, and "stream ended before the model stopped" was
    // asked again and again, though the server had said why it stopped.
    struct Case {
        const char* who;
        Dialect dialect;
        std::string body;
        int status;
        bool retryable;
        const char* said;
    };

    const auto c = GENERATE(
        // lmstudio-ai/lmstudio-bug-tracker#237 and the reports of 2026 after it: too long, so no
        // wait helps (is_context_overflow), whatever the status.
        Case{
            "LM Studio",
            Dialect::openai_chat,
            "event: error\n"
            R"(data: {"error":{"message":"The number of tokens to keep from the initial prompt is greater than the context length. Try to load the model with a larger context length, or provide a shorter input","type":"internal_error","param":null,"code":"unknown"}})"
            "\n\n",
            500,
            false,
            "greater than the context length"},
        Case{
            "LM Studio, a string",
            Dialect::openai_chat,
            R"(data: {"error":"The number of tokens to keep from the initial prompt is greater than the context length."})"
            "\n\n",
            500,
            false,
            "greater than the context length"},
        // text-generation-inference, router/src/server.rs and infer/mod.rs (error_type).
        Case{
            "TGI",
            Dialect::openai_chat,
            R"(data: {"error":"Request failed during generation: CUDA out of memory","error_type":"generation"})"
            "\n\n",
            500,
            true,
            "CUDA out of memory"},
        Case{"TGI, overloaded",
             Dialect::openai_chat,
             R"(data: {"error":"Model is overloaded","error_type":"overloaded"})"
             "\n\n",
             529,
             true,
             "Model is overloaded"},
        Case{
            "TGI, a wrong request",
            Dialect::openai_chat,
            R"(data: {"error":"Input validation error: `temperature` must be strictly positive","error_type":"validation"})"
            "\n\n",
            400,
            false,
            "strictly positive"},
        // sglang, entrypoints/openai/serving_base.py: ErrorResponse(object="error"); older vLLM.
        Case{
            "SGLang",
            Dialect::openai_chat,
            R"(data: {"object":"error","message":"The engine died.","type":"InternalServerError","param":null,"code":500})"
            "\n\n",
            500,
            true,
            "The engine died."},
        // litellm/proxy/_types.py: ProxyException.code is a string.
        Case{
            "LiteLLM",
            Dialect::openai_chat,
            R"(data: {"error":{"message":"litellm.ServiceUnavailableError: upstream","type":"None","param":"None","code":"503"}})"
            "\n\n",
            503,
            true,
            "ServiceUnavailableError"},
        Case{"in plain text",
             Dialect::openai_chat,
             "event: error\ndata: upstream connect error\n\n",
             500,
             true,
             "upstream connect error"},
        Case{"without a type",
             Dialect::anthropic,
             "event: error\ndata: {\"message\":\"the upstream is gone\"}\n\n",
             500,
             true,
             "the upstream is gone"},
        Case{"wrapped, without a code or a type",
             Dialect::openai_chat,
             R"(data: {"error":{"message":"the upstream is gone"}})"
             "\n\n",
             500,
             true,
             "the upstream is gone"},
        Case{"the same with both null",
             Dialect::anthropic,
             R"(data: {"error":{"message":"the upstream is gone","type":null,"code":null}})"
             "\n\n",
             500,
             true,
             "the upstream is gone"},
        Case{"the same as a response that failed",
             Dialect::openai_responses,
             R"(data: {"type":"response.failed","response":{"error":{"message":"it is gone"}}})"
             "\n\n",
             500,
             true,
             "it is gone"},
        Case{"wrapped, with a word of OpenRouter's that nobody listed",
             Dialect::openai_chat,
             R"(data: {"error":{"message":"no","metadata":{"error_type":"invalid_request"}}})"
             "\n\n",
             400,
             false,
             "no"},
        Case{"OpenAI's shape in Anthropic's format",
             Dialect::anthropic,
             R"(data: {"error":{"message":"slow down","type":"rate_limit_error"}})"
             "\n\n",
             429,
             true,
             "slow down"},
        Case{"Chat's shape in Responses' format",
             Dialect::openai_responses,
             R"(data: {"error":{"message":"no credit","code":402}})"
             "\n\n",
             402,
             false,
             "no credit"});
    CAPTURE(c.who);
    FakeTransport transport;
    transport.push(response(200, c.body, {{"content-type", "text/event-stream"}}));
    auto endpoint = chat_endpoint();
    endpoint.dialect = c.dialect;
    Provider p(endpoint, {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::stream);
    CHECK(r.error().status == c.status);
    CHECK(is_retryable(r.error()) == c.retryable);
    INFO(describe(r.error()));
    CHECK(describe(r.error()).contains(c.said));
}

TEST_CASE("stream: a chunk that says there is no error is none", "[provider][stream]") {
    FakeTransport transport;
    transport.push(response(
        200,
        R"(data: {"error":null,"object":"chat.completion.chunk","choices":[{"index":0,"delta":{"content":"Hi"}}]})"
        "\n\n"
        R"(data: {"error":"","choices":[{"index":0,"delta":{},"finish_reason":"stop"}]})"
        "\n\ndata: [DONE]\n\n",
        {{"content-type", "text/event-stream"}}));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(text_of(*r) == "Hi");
}

TEST_CASE("stream: a character cut in two between events is whole again", "[provider][stream]") {
    // Failure first: "malformed stream event", and the reply was lost.
    struct Case {
        const char* who;
        std::vector<std::string> pieces; // as they stand in the JSON
        std::string text;
    };

    const std::string pizza = "\xF0\x9F\x8D\x95";
    const std::vector<Case> cases{
        {.who = "cut", .pieces = {R"(a \ud83c)", R"(\udf55 b)"}, .text = "a " + pizza + " b"},
        {.who = "alone in its event",
         .pieces = {R"(a)", R"(\uD83C)", R"(\uDF55)"},
         .text = "a" + pizza},
        {.who = "cut twice in a row",
         .pieces = {R"(\ud83c)", R"(\udf55\ud83c)", R"(\udf55)"},
         .text = pizza + pizza},
        {.who = "whole", .pieces = {R"(\ud83c\udf55)", R"(!)"}, .text = pizza + "!"},
        {.who = "a first half alone", .pieces = {R"(a\ud83c)", R"(b)"}, .text = "ab"},
        {.who = "a second half alone",
         .pieces = {R"(a\udf55)", R"(b)"},
         .text = "a\xEF\xBF\xBD"
                 "b"},
        {.who = "only written so",
         .pieces = {R"(C:\\ud83c)", R"(\\\ud83c)", R"(\udf55)"},
         .text = "C:\\ud83c\\" + pizza},
    };
    const auto chunk = [](std::string_view delta) {
        return std::format("data: {{\"choices\":[{{\"index\":0,\"delta\":{}}}]}}\n\n", delta);
    };
    const std::string end =
        "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
        "data: [DONE]\n\n";
    for (const auto& c : cases) {
        CAPTURE(c.who);
        std::string text;
        std::string args = chunk(
            R"({"tool_calls":[{"index":0,"id":"a","function":{"name":"write","arguments":"{\"text\":\""}}]})");
        for (const auto& piece : c.pieces) {
            text += chunk(std::format(R"({{"content":"{}"}})", piece));
            args += chunk(std::format(
                R"({{"tool_calls":[{{"index":0,"function":{{"arguments":"{}"}}}}]}})", piece));
        }
        args += chunk(R"({"tool_calls":[{"index":0,"function":{"arguments":"\"}"}}]})");
        FakeTransport transport;
        transport.push(response(200, text + end, {{"content-type", "text/event-stream"}}));
        transport.push(response(200, args + end, {{"content-type", "text/event-stream"}}));
        Provider p(chat_endpoint(), {.transport = transport});
        RecordingSink sink;
        const auto said = run(p.stream(hello(), sink));
        REQUIRE(said.has_value());
        CHECK(text_of(*said) == c.text);
        const auto called = run(p.stream(hello(), sink));
        REQUIRE(called.has_value());
        if (std::string_view{c.who} != "only written so") { // an escape of the arguments' own then
            const auto& call = std::get<ToolCall>(called->parts.at(0));
            CHECK(call.raw_args.empty());
            CHECK(call.args.at("text").as_string() == c.text);
        }
    }
}

TEST_CASE("stream: the halves of a character are put together within one field and one call",
          "[provider][stream]") {
    // Failure first: one half was kept for the whole stream, so the next field that began with the
    // other kind got a character of both.
    const std::string pizza = "\xF0\x9F\x8D\x95";
    const std::string smile = "\xF0\x9F\x98\x80";
    const auto reply_to = [](Dialect dialect, const std::vector<std::string>& payloads) {
        std::string body;
        for (const auto& payload : payloads) {
            body += "data: " + payload + "\n\n";
        }
        FakeTransport transport;
        transport.push(response(200, body, {{"content-type", "text/event-stream"}}));
        auto endpoint = chat_endpoint();
        endpoint.dialect = dialect;
        Provider p(endpoint, {.transport = transport});
        RecordingSink sink;
        auto reply = run(p.stream(hello(), sink));
        REQUIRE(reply.has_value());
        return std::move(*reply);
    };
    const auto chat = [&](std::vector<std::string> deltas) {
        for (auto& delta : deltas) {
            delta = std::format(R"({{"choices":[{{"index":0,"delta":{}}}]}})", delta);
        }
        deltas.emplace_back(R"({"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]})");
        deltas.emplace_back("[DONE]");
        return reply_to(Dialect::openai_chat, deltas);
    };
    const auto text_arg = [](const Part& part) {
        const auto& call = std::get<ToolCall>(part);
        CHECK(call.raw_args.empty());
        return std::string{call.args.at("text").as_string()};
    };

    // The text ended in half a character, and the call's arguments begin with half of another.
    const auto mixed = chat(
        {R"({"content":"Look \ud83c"})",
         R"({"tool_calls":[{"index":0,"id":"a","function":{"name":"write","arguments":"{\"text\":\""}}]})",
         R"({"tool_calls":[{"index":0,"function":{"arguments":"\ude00\"}"}}]})"});
    REQUIRE(mixed.parts.size() == 2);
    CHECK(text_of(mixed) == "Look ");
    CHECK(text_arg(mixed.parts.at(1)) == "\xEF\xBF\xBD");

    // Two calls side by side, each cut: also where both pieces come in one event.
    const auto both = chat(
        {R"({"tool_calls":[{"index":0,"id":"a","function":{"name":"write","arguments":"{\"text\":\""}},{"index":1,"id":"b","function":{"name":"write","arguments":"{\"text\":\""}}]})",
         R"({"tool_calls":[{"index":0,"function":{"arguments":"\ud83c"}}]})",
         R"({"tool_calls":[{"index":1,"function":{"arguments":"\ud83d"}}]})",
         R"({"tool_calls":[{"index":0,"function":{"arguments":"\udf55\ud83c"}},{"index":1,"function":{"arguments":"\ude00\ud83d"}}]})",
         R"({"tool_calls":[{"index":1,"function":{"arguments":"\ude00\"}"}},{"index":0,"function":{"arguments":"\udf55\"}"}}]})"});
    REQUIRE(both.parts.size() == 2);
    CHECK(text_arg(both.parts.at(0)) == pizza + pizza);
    CHECK(text_arg(both.parts.at(1)) == smile + smile);

    // A server that numbers every call 0: the next one is told by its id, and takes over nothing.
    const auto reused = chat(
        {R"({"tool_calls":[{"index":0,"id":"a","function":{"name":"write","arguments":"{\"text\":\"1\ud83c"}}]})",
         R"({"tool_calls":[{"index":0,"id":"b","function":{"name":"write","arguments":"\ude00 2"}}]})"});
    REQUIRE(reused.parts.size() == 2);
    CHECK(std::get<ToolCall>(reused.parts.at(0)).raw_args == "{\"text\":\"1");
    CHECK(std::get<ToolCall>(reused.parts.at(1)).raw_args == "\xEF\xBF\xBD 2");

    // OpenRouter says a thought twice in a chunk, the second time as what is sent back.
    const auto thought = chat(
        {R"({"reasoning":"Hm \ud83c","reasoning_details":[{"type":"reasoning.text","index":0,"text":"Hm \ud83c"}]})",
         R"({"reasoning":"\udf55","reasoning_details":[{"type":"reasoning.text","index":0,"text":"\udf55"}]})",
         R"({"content":"Yes"})"});
    REQUIRE(thought.parts.size() == 2);
    const auto& kept = std::get<Thinking>(thought.parts.at(0));
    CHECK(kept.text == "Hm " + pizza);
    CHECK(kept.signature.contains("\"text\":\"Hm " + pizza + "\""));

    // A thought and the text after it, in Anthropic's blocks.
    const auto blocks = reply_to(
        Dialect::anthropic,
        {R"({"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":""}})",
         R"({"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":"Hm \ud83c"}})",
         R"({"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}})",
         R"({"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"\ud83d"}})",
         R"({"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":"\udf55"}})",
         R"({"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"\ude00"}})",
         R"({"type":"message_delta","delta":{"stop_reason":"end_turn"}})",
         R"({"type":"message_stop"})"});
    CHECK(text_of(blocks) == smile);

    // Responses: what was streamed is compared with the finished item, which has it whole.
    const auto item = reply_to(
        Dialect::openai_responses,
        {R"({"type":"response.output_item.added","output_index":0,"item":{"type":"function_call","id":"f1","call_id":"c1","name":"write"}})",
         R"({"type":"response.function_call_arguments.delta","item_id":"f1","delta":"{\"text\":\"\ud83c"})",
         R"({"type":"response.output_text.delta","item_id":"m1","delta":"\ud83d"})",
         R"({"type":"response.function_call_arguments.delta","item_id":"f1","delta":"\udf55\"}"})",
         R"({"type":"response.output_text.delta","item_id":"m1","delta":"\ude00"})",
         R"({"type":"response.function_call_arguments.done","item_id":"f1","arguments":"{\"text\":\"\ud83c\udf55\"}"})",
         R"({"type":"response.completed","response":{"output":[]}})"});
    CHECK(text_of(item) == smile);
    CHECK(text_arg(item.parts.at(0)) == pizza);

    // The parts of one item are texts of their own.
    const auto parts = reply_to(
        Dialect::openai_responses,
        {R"({"type":"response.reasoning_summary_text.delta","item_id":"r1","output_index":0,"summary_index":0,"delta":"Hm\ud83c"})",
         R"({"type":"response.reasoning_summary_text.delta","item_id":"r1","output_index":0,"summary_index":1,"delta":"\ude00"})",
         R"({"type":"response.output_text.delta","item_id":"m1","output_index":1,"content_index":0,"delta":"A\ud83c"})",
         R"({"type":"response.output_text.delta","item_id":"m1","output_index":1,"content_index":1,"delta":"\ude00B\ud83d"})",
         R"({"type":"response.output_text.delta","item_id":"m1","output_index":1,"content_index":1,"delta":"\ude00"})",
         R"({"type":"response.completed","response":{"output":[]}})"});
    CHECK(std::get<Thinking>(parts.parts.at(0)).text == "Hm\xEF\xBF\xBD");
    CHECK(text_of(parts) == "A\xEF\xBF\xBD"
                            "B" +
                                smile);

    // Also where two of them come side by side.
    const auto beside = reply_to(
        Dialect::openai_responses,
        {R"({"type":"response.reasoning_summary_text.delta","item_id":"r1","output_index":0,"summary_index":0,"delta":"\ud83d"})",
         R"({"type":"response.reasoning_summary_text.delta","item_id":"r1","output_index":0,"summary_index":1,"delta":"\ud83c"})",
         R"({"type":"response.reasoning_summary_text.delta","item_id":"r1","output_index":0,"summary_index":0,"delta":"\ude00"})",
         R"({"type":"response.reasoning_summary_text.delta","item_id":"r1","output_index":0,"summary_index":1,"delta":"\udf55"})",
         R"({"type":"response.completed","response":{"output":[]}})"});
    CHECK(std::get<Thinking>(beside.parts.at(0)).text == std::string(smile) + std::string(pizza));
}

TEST_CASE("stream: what lol does not read of a chunk is not kept", "[provider][stream]") {
    // Failure first: half a character was kept for each field that ended in one, whoever it was
    // for, and the cap on a turn counts only what is read.
    class Chatty final : public Transport {
    public:
        boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
        request(lol::net::Request /*request*/) override {
            co_return std::unexpected(net_error(lol::net::Code::connect, "unused"));
        }

        boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
        stream(lol::net::Request /*request*/, lol::net::OnChunk on_chunk) override {
            constexpr int kChunks = 16'000;
            for (int i = 0; i < kChunks; ++i) {
                const auto chunk = std::format(
                    "data: {{\"{}{}\":\"\\ud83c\",\"choices\":[{{\"index\":0,\"delta\":{{"
                    "\"content\":\"{} \"}}}}]}}\n\n",
                    std::string(2000, 'k'),
                    i,
                    i);
                if (on_chunk(std::span<const char>(chunk)) != lol::net::Next::more) {
                    break;
                }
                if (i == kChunks / 4) {
                    early = lol::test::resident_kb(::getpid());
                }
            }
            late = lol::test::resident_kb(::getpid());
            co_return response(200, "", {{"content-type", "text/event-stream"}});
        }

        std::size_t early = 0;
        std::size_t late = 0;
    };

    Chatty transport;
    Provider p(chat_endpoint(), {.transport = transport});
    NullSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value()); // it never said that it was done
    CHECK(r.error().kind == ErrorKind::truncated);
    REQUIRE(transport.late > 0);
    INFO("KiB held: " << transport.early << ", then " << transport.late);
    if (!lol::test::sanitized()) {
        CHECK(transport.late < transport.early + std::size_t{4} * 1024); // it was 24 MiB more
    }
}

namespace {

// Sends its pieces with time between them, and nothing after the last.
class Drip final : public Transport {
public:
    struct Piece {
        std::chrono::seconds after;
        std::string bytes;
    };

    Drip(FakeClock& clock, std::vector<Piece> pieces) : clock_(clock), pieces_(std::move(pieces)) {}

    boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
    request(lol::net::Request /*request*/) override {
        co_return std::unexpected(net_error(lol::net::Code::connect, "unused"));
    }

    boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
    stream(lol::net::Request /*request*/, lol::net::OnChunk on_chunk) override {
        for (const auto& piece : pieces_) {
            clock_.advance(piece.after);
            ++sent;
            if (on_chunk(std::span<const char>(piece.bytes)) != lol::net::Next::more) {
                break;
            }
        }
        co_return response(200, "", {{"content-type", "text/event-stream"}});
    }

    std::size_t sent = 0;

private:
    FakeClock& clock_;
    std::vector<Piece> pieces_;
};

// `bytes` every 15 s for so long.
void hold(std::vector<Drip::Piece>& pieces, std::chrono::seconds time, std::string_view bytes) {
    constexpr std::chrono::seconds kGap{15};
    pieces.insert(pieces.end(),
                  static_cast<std::size_t>(time / kGap),
                  {.after = kGap, .bytes = std::string{bytes}});
}

constexpr std::string_view kComment = ": keep-alive\n\n";
constexpr std::string_view kPing = "event: ping\ndata: {\"type\":\"ping\"}\n\n";
constexpr std::chrono::hours kDay{24};

} // namespace

TEST_CASE("stream: a server that only holds the line open is given up like a lost connection",
          "[provider][stream]") {
    // Failure first: bytes kept coming, so no idle limit ended it and the run stood still for good.
    const auto dialect =
        GENERATE(Dialect::anthropic, Dialect::openai_chat, Dialect::openai_responses);
    const bool spoke = GENERATE(false, true);
    CAPTURE(to_string(dialect), spoke);
    std::vector<Drip::Piece> pieces;
    if (spoke) {
        pieces.push_back(
            {.after = std::chrono::seconds{1},
             .bytes =
                 dialect == Dialect::anthropic
                     ? R"(data: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":"Hi"}})"
                 : dialect == Dialect::openai_chat
                     ? R"(data: {"choices":[{"index":0,"delta":{"content":"Hi"}}]})"
                     : R"(data: {"type":"response.output_text.delta","delta":"Hi"})"});
        pieces.back().bytes += "\n\n";
    }
    hold(pieces, kDay, dialect == Dialect::anthropic ? kPing : kComment);
    FakeClock clock;
    Drip transport(clock, std::move(pieces));
    auto endpoint = chat_endpoint();
    endpoint.dialect = dialect;
    Provider p(endpoint, {.transport = transport, .clock = &clock});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(transport.sent * 15 >= 600);
    CHECK(transport.sent * 15 <= 660);
    CHECK(r.error().kind == ErrorKind::transport);
    CHECK(r.error().output_started == spoke);
    CHECK(is_retryable(r.error()) == !spoke);
    CHECK(can_fail_over(r.error()) == !spoke);
    CHECK(is_cut_off(r.error()) == spoke);
    CHECK(in_brief(r.error()) == "nothing but keep-alives for 10 min");
    CHECK(r.error().at_most != Usage{}); // it may have thought all the while: billed
}

TEST_CASE("stream: a long silent thought is waited for", "[provider][stream]") {
    constexpr std::string_view kStart =
        R"(data: {"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":"","signature":""}})"
        "\n\n";
    constexpr std::string_view kEmpty = // what the API sends while it does not show the thinking
        R"(data: {"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":""}})"
        "\n\n";
    const auto answer = fixture("anthropic/text.sse").body;

    struct Case {
        const char* who;
        std::int64_t max_tokens;
        std::chrono::seconds time;
        std::string_view bytes;
        bool waits;
    };

    const auto c = GENERATE_REF(
        Case{"pings, under the least", 16384, std::chrono::minutes{9}, kPing, true},
        // 128k tokens at the 115 a second that were measured are 19 minutes, at 30 a second 71.
        Case{"pings, a reply of 128k tokens", 128'000, std::chrono::minutes{70}, kPing, true},
        Case{"pings, longer than that takes", 128'000, std::chrono::minutes{73}, kPing, false},
        Case{"empty pieces of thinking", 16384, std::chrono::hours{3}, kEmpty, true});
    CAPTURE(c.who);
    std::vector<Drip::Piece> pieces{
        {.after = std::chrono::minutes{9}, .bytes = std::string{kStart}}};
    hold(pieces, c.time, c.bytes);
    pieces.push_back({.after = std::chrono::seconds{15}, .bytes = answer});
    FakeClock clock;
    Drip transport(clock, std::move(pieces));
    auto endpoint = chat_endpoint();
    endpoint.dialect = Dialect::anthropic;
    Provider p(endpoint, {.transport = transport, .clock = &clock});
    auto request = hello();
    request.max_tokens = c.max_tokens;
    RecordingSink sink;
    const auto r = run(p.stream(request, sink));
    CHECK(r.has_value() == c.waits);
    if (r) {
        CHECK(text_of(*r) == "Hello from lol.");
    }
}

TEST_CASE("stream: how long a silence is waited out is a multiple that the request names",
          "[provider][stream]") {
    // Else a thought that takes longer than lol waits is billed again and again, and never heard.
    std::vector<Drip::Piece> pieces;
    hold(pieces, std::chrono::minutes{15}, kPing);
    pieces.push_back(
        {.after = std::chrono::seconds{15}, .bytes = fixture("anthropic/text.sse").body});
    FakeClock clock;
    Drip transport(clock, std::move(pieces));
    auto endpoint = chat_endpoint();
    endpoint.dialect = Dialect::anthropic;
    Provider p(endpoint, {.transport = transport, .clock = &clock});
    RecordingSink sink;
    auto request = hello();
    // The same each time: what the calls of other agents met is no reason to wait longer.
    for (int agent = 0; agent < 4; ++agent) {
        const auto r = run(p.stream(request, sink));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().silent == std::chrono::minutes{10});
    }
    request.patience = 2;
    CHECK(run(p.stream(request, sink)).has_value());
}

TEST_CASE("stream: a clock that jumps is no silence", "[provider][stream]") {
    // The lid was shut for a night in the middle of a thought, and the connection lived.
    std::vector<Drip::Piece> pieces{
        {.after = std::chrono::seconds{1}, .bytes = std::string{kPing}},
        {.after = kDay, .bytes = std::string{kPing}},
        {.after = std::chrono::seconds{15}, .bytes = fixture("anthropic/text.sse").body}};
    FakeClock clock;
    Drip transport(clock, std::move(pieces));
    auto endpoint = chat_endpoint();
    endpoint.dialect = Dialect::anthropic;
    Provider p(endpoint, {.transport = transport, .clock = &clock});
    RecordingSink sink;
    CHECK(run(p.stream(hello(), sink)).has_value());
}

TEST_CASE("stream: a reply that is whole is kept when its server then only holds the line open",
          "[provider][stream]") {
    auto body = fixture("openrouter/text.sse").body;
    body.resize(body.find("data: [DONE]"));
    std::vector<Drip::Piece> pieces{{.after = std::chrono::seconds{1}, .bytes = body}};
    hold(pieces, kDay, kComment);
    FakeClock clock;
    Drip transport(clock, std::move(pieces));
    Provider p(chat_endpoint(), {.transport = transport, .clock = &clock});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(text_of(*r) == "Hello from lol.");
    CHECK(transport.sent < 60);
}

TEST_CASE("stream: a reply that would not end is ended, as at max_tokens", "[provider][stream]") {
    // Failure first: seen live, a call whose arguments went on as blanks held an unattended run
    // until its timeout: bytes kept coming, so no idle limit could end it.
    const auto chunk = [](const boost::json::object& delta) {
        return std::format("data: {}\n\n",
                           boost::json::serialize(boost::json::object{
                               {"choices", {{{"index", 0}, {"delta", delta}}}}}));
    };
    const auto args = [&](std::string_view fragment) {
        return chunk({{"tool_calls",
                       {{{"index", 0},
                         {"id", "c1"},
                         {"function", {{"name", "write"}, {"arguments", fragment}}}}}}});
    };

    struct Case {
        std::string name;
        std::string head;
        std::function<std::string(int)> next;
        std::size_t most;       // events passed on, at the most
        std::string left = ","; // how what is kept of a call's arguments ends
    };

    const std::vector<Case> cases{
        {.name = "blanks in the arguments",
         .head = args(R"({"path":"README.md",)"),
         .next = [&](int i) { return args(i % 2 == 0 ? " " : "\n"); },
         .most = 2100},
        {.name = "blanks alone", // failure first: none was left, and the call ran without arguments
         .head = args(" "),
         .next = [&](int i) { return args(i % 2 == 0 ? " " : "\n"); },
         .most = 2100,
         .left = " "},
        {.name = "blanks after a string that ends in a backslash",
         .head = args(R"({"path":"C:\\\\","content":"say \"hi\"",)"),
         .next = [&](int i) { return args(i % 2 == 0 ? " " : "\n"); },
         .most = 2100},
        {.name = "the same piece",
         .head = chunk({{"content", "Here: "}}),
         .next = [&](int /*i*/) { return chunk({{"content", "ha"}}); },
         .most = 2100},
        {.name = "nothing lol reads",
         .head = chunk({{"content", "Here: "}}),
         .next = [&](int /*i*/) { return chunk({{"thoughts", "hm"}}); },
         .most = 3},
        {.name = "max_tokens not passed on",
         .head = chunk({{"content", "Here: "}}),
         .next = [&](int i) { return chunk({{"content", std::format("w{:05} ", i)}}); },
         .most = 20'500},
    };
    for (const auto& c : cases) {
        CAPTURE(c.name);
        std::string body = c.head;
        for (int i = 0; i < 40'000; ++i) {
            body += c.next(i);
        }
        FakeTransport transport;
        transport.chunk_size = 1 << 14U;
        transport.push(response(200, std::move(body), {{"content-type", "text/event-stream"}}));
        Provider p(chat_endpoint(), {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(hello(), sink));
        REQUIRE(r.has_value());
        CHECK(r->stop == StopReason::max_tokens);
        CHECK(r->usage == Usage{}); // for the router to estimate
        REQUIRE_FALSE(r->parts.empty());
        if (const auto* call = std::get_if<ToolCall>(&r->parts.back())) {
            CHECK(call->raw_args.ends_with(c.left)); // not all blanks, sent back on every request
            CHECK(call->raw_args.size() < 100);
        }
        CHECK(sink.lines.size() < c.most);
        CHECK(sink.lines.back() == "stop:max_tokens");
    }
}

TEST_CASE("stream: a reply lol stopped reading keeps the counts that came", "[provider][stream]") {
    // Failure first: Anthropic says the input and its cache at the start, and all of it was lost.
    std::string body =
        R"(data: {"type":"message_start","message":{"usage":{"input_tokens":50,)"
        R"("cache_read_input_tokens":9000,"cache_creation_input_tokens":700,"output_tokens":1}}})"
        "\n\n"
        R"(data: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}})"
        "\n\n";
    for (int i = 0; i < 3000; ++i) {
        body += R"(data: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta",)"
                R"("text":"ha"}})"
                "\n\n";
    }
    FakeTransport transport;
    transport.push(response(200, std::move(body), {{"content-type", "text/event-stream"}}));
    auto endpoint = chat_endpoint();
    endpoint.dialect = Dialect::anthropic;
    Provider p(endpoint, {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->stop == StopReason::max_tokens);
    // The output's last count never came: 0, for the router to estimate.
    CHECK(r->usage == Usage{.in = 50, .out = 0, .cache_read = 9000, .cache_write = 700});
}

TEST_CASE("stream: an error after a long silence is the error, no cut reply",
          "[provider][stream]") {
    std::string body = "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Hi\"}}]}\n\n";
    for (int i = 0; i < 20'480; ++i) { // as many as are waited for at the default max_tokens
        body += "data: {\"choices\":[{\"index\":0,\"delta\":{\"thoughts\":\"hm\"}}]}\n\n";
    }
    body += "data: {\"error\":{\"code\":502,\"message\":\"upstream\"}}\n\n";
    FakeTransport transport;
    transport.chunk_size = 1 << 14U;
    transport.push(response(200, std::move(body), {{"content-type", "text/event-stream"}}));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().status == 502);
}

TEST_CASE("stream: a long reply that is going somewhere is left alone", "[provider][stream]") {
    // A big file written in one call: deep indents, a table's rulers, sent letter by letter.
    std::string file;
    for (int i = 0; i < 600; ++i) {
        file += std::format("{}case {}: return {};\n", std::string(40, ' '), i, i * 7);
        file += std::string(60, '-') + "\n";
    }
    const auto text = boost::json::serialize(boost::json::object{{"path", "a"}, {"content", file}});
    REQUIRE(text.size() > 65'000);
    std::string body;
    for (const char letter : text) {
        body += std::format(
            "data: {}\n\n",
            boost::json::serialize(boost::json::object{
                {"choices",
                 {{{"index", 0},
                   {"delta",
                    {{"tool_calls",
                      {{{"index", 0},
                        {"id", "c1"},
                        {"function",
                         {{"name", "write"}, {"arguments", std::string(1, letter)}}}}}}}}}}}}));
    }
    body += R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]})"
            "\n\ndata: [DONE]\n\n";
    FakeTransport transport;
    transport.chunk_size = 1 << 16U;
    transport.push(response(200, std::move(body), {{"content-type", "text/event-stream"}}));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->stop == StopReason::tool_use);
    CHECK(std::get<ToolCall>(r->parts.back()).args.at("content").as_string() ==
          std::string_view{file});
}

TEST_CASE("stream: a file's text may be blanks or one letter for kilobytes", "[provider][stream]") {
    // Failure first: 2 KB of blanks in a file ended the call that wrote it as a loop.
    const auto file = R"(say "\)" + std::string(5000, ' ') + std::string(5000, '=');
    const auto text = boost::json::serialize(boost::json::object{{"path", "a"}, {"content", file}});
    for (const std::size_t size : {1U, 16U}) { // letter by letter, and as a tokenizer cuts it
        CAPTURE(size);
        std::string body;
        for (std::size_t at = 0; at < text.size(); at += size) {
            body += std::format(
                "data: {}\n\n",
                boost::json::serialize(boost::json::object{
                    {"choices",
                     {{{"index", 0},
                       {"delta",
                        {{"tool_calls",
                          {{{"index", 0},
                            {"id", "c1"},
                            {"function",
                             {{"name", "write"}, {"arguments", text.substr(at, size)}}}}}}}}}}}}));
        }
        body += R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]})"
                "\n\ndata: [DONE]\n\n";
        FakeTransport transport;
        transport.chunk_size = 1 << 16U;
        transport.push(response(200, std::move(body), {{"content-type", "text/event-stream"}}));
        Provider p(chat_endpoint(), {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(hello(), sink));
        REQUIRE(r.has_value());
        CHECK(r->stop == StopReason::tool_use);
        const auto& args = std::get<ToolCall>(r->parts.back()).args;
        CHECK((args.contains("content") && args.at("content").as_string() == file));
    }
}

TEST_CASE("stream: a call that starts inside another's string leaves that string open",
          "[provider][stream]") {
    // Failure first: the blanks after it were counted as between two values, and ended the reply.
    const auto args = [](int index, std::string_view fragment) {
        return std::format(
            "data: {}\n\n",
            boost::json::serialize(boost::json::object{
                {"choices",
                 {{{"index", 0},
                   {"delta",
                    {{"tool_calls",
                      {{{"index", index},
                        {"id", std::format("c{}", index)},
                        {"function", {{"name", "write"}, {"arguments", fragment}}}}}}}}}}}}));
    };
    std::string body = args(0, R"({"path":"a","content":")") + args(1, R"({"path":"b"})");
    for (int i = 0; i < 300; ++i) {
        body += args(0, std::string(16, ' '));
    }
    body += args(0, "\"}") +
            R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]})"
            "\n\ndata: [DONE]\n\n";
    FakeTransport transport;
    transport.push(response(200, std::move(body), {{"content-type", "text/event-stream"}}));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(r->stop == StopReason::tool_use);
    REQUIRE(r->parts.size() == 2);
    const auto& first = std::get<ToolCall>(r->parts.front()).args;
    CHECK((first.contains("content") && first.at("content").as_string() == std::string(4800, ' ')));
}

TEST_CASE("errors: a spent balance is not a rate limit, and a plan's window is not a spent balance",
          "[provider][stream]") {
    // Failure first: z.ai's empty balance is a 429, so an unattended run waited for it without
    // end; Kimi's five-hour window is a 403, so the run ended a few hours before it could go on.
    struct Case {
        const char* fixture;
        bool spent;
        bool retryable;
    };

    const auto c = GENERATE(Case{"zai/429-balance.http", true, false},
                            Case{"zai/429-window.http", false, true},
                            Case{"zai/429.http", false, true},
                            Case{"moonshot/403-window.http", false, true},
                            Case{"anthropic/400-credit.http", true, false},
                            Case{"anthropic/429.http", false, true},
                            Case{"router/400-context.http", false, false});
    CAPTURE(c.fixture);
    FakeTransport transport;
    transport.push_fixture(c.fixture);
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(out_of_credit(r.error()) == c.spent);
    CHECK(is_retryable(r.error()) == c.retryable);
    // Another provider may well have fuel left.
    CHECK(can_fail_over(r.error()) == (c.spent || c.retryable));
}

TEST_CASE("errors: a gateway that says no wait helps is believed over the vendor's words",
          "[provider][stream]") {
    const std::string words = R"("message":"You've reached your 5-hour usage limit.")";
    const auto refused = [&](std::string_view router) {
        return Error{.kind = ErrorKind::http,
                     .status = 403,
                     .body = std::format(R"({{"error":{{{}{}}}}})", words, router)};
    };
    CHECK(is_retryable(refused("")));
    const auto told = refused(R"(,"router":{"code":"plan_ended","retryable":false})");
    CHECK_FALSE(is_retryable(told));
    CHECK_FALSE(can_fail_over(told));
}

TEST_CASE("errors: a request over the key's tokens per minute is too long, not too early",
          "[provider][stream]") {
    // Failure first: a 429 like any other, so it was sent again every few minutes, never fitting.
    FakeTransport transport;
    transport.push_fixture("openai/429-request-too-large.http");
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK_FALSE(is_retryable(r.error()));
    CHECK_FALSE(usage_limit_reset(r.error(), FakeClock{}.now()).has_value());
    CHECK(is_context_overflow(r.error()));
    CHECK_FALSE(context_limit_from_error(r.error().body)); // the key's limit, not the model's
}

TEST_CASE("errors: MiniMax says what went wrong beside a 200", "[provider][stream]") {
    for (const bool streamed : {true, false}) {
        CAPTURE(streamed);
        FakeTransport transport;
        if (streamed) {
            transport.push_fixture("minimax/balance.sse");
        } else {
            transport.push(response(
                200,
                R"({"base_resp":{"status_code":1008,"status_msg":"insufficient balance"}})",
                {{"content-type", "application/json"}}));
        }
        Provider p(chat_endpoint(), {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(hello(), sink));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().status == 402);
        CHECK(out_of_credit(r.error()));
        CHECK(describe(r.error()).contains("insufficient balance"));
    }
}

TEST_CASE("errors: z.ai's and Kimi's words for a request that is too long", "[provider][stream]") {
    for (const auto* name : {"zai/400-overflow.http", "moonshot/400-overflow.http"}) {
        CAPTURE(name);
        FakeTransport transport;
        transport.push_fixture(name);
        Provider p(chat_endpoint(), {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(hello(), sink));
        REQUIRE_FALSE(r.has_value());
        CHECK(is_context_overflow(r.error()));
    }
    CHECK(context_limit_from_error(fixture("moonshot/400-overflow.http").body) == 262144);
}

TEST_CASE("stream: an overflow reported in-stream states the window, as a 400 body does",
          "[provider][stream]") {
    for (const auto* name : {"anthropic/overflow.sse", "openrouter/overflow.sse"}) {
        CAPTURE(name);
        FakeTransport transport;
        transport.push_fixture(name);
        Provider p(Endpoint{.name = "p",
                            .base_url = "https://llm.example.test/v1",
                            .key = "k",
                            .dialect = std::string_view{name}.starts_with("anthropic")
                                           ? Dialect::anthropic
                                           : Dialect::openai_chat},
                   {.transport = transport});
        RecordingSink sink;
        const auto r = run(p.stream(hello(), sink));
        REQUIRE_FALSE(r.has_value());
        CHECK((r.error().status == 400 || r.error().status == 413));
        CHECK(context_limit_from_error(r.error().body).has_value());
    }
}

TEST_CASE("stream: a 400 asking for what the history needs turns its quirk on for the re-send",
          "[provider][stream][quirks]") {
    struct Case {
        const char* fixture;
        bool Quirks::* flag;
    };

    const auto c =
        GENERATE(Case{"router/400-tools-required.http", &Quirks::tools_with_tool_history},
                 Case{"router/400-toolconfig.http", &Quirks::tools_with_tool_history},
                 Case{"router/400-tool-result-name.http", &Quirks::tool_result_name},
                 Case{"router/400-user-after-tool.http", &Quirks::assistant_after_tool_result});
    CAPTURE(c.fixture);
    FakeTransport transport;
    MemoryKv kv;
    transport.push_fixture(c.fixture);
    transport.push_fixture("vllm/text.sse");
    Provider p(chat_endpoint(), {.transport = transport, .cache = &kv});
    REQUIRE_FALSE(p.quirks_for("m").*c.flag);
    // A compaction call: a tool history, no tools, then the user's turn.
    Request request = hello();
    request.messages.push_back(
        Message{.role = Role::assistant, .parts = {ToolCall{.id = "call_1", .name = "read"}}});
    request.messages.push_back(
        Message{.role = Role::tool, .parts = {ToolResult{.call_id = "call_1", .content = "data"}}});
    request.messages.push_back(Message{.role = Role::user, .parts = {Text{"summarise"}}});
    RecordingSink sink;
    REQUIRE(run(p.stream(request, sink)).has_value());
    REQUIRE(transport.requests.size() == 2);
    CHECK(p.quirks_for("m").*c.flag);
    CHECK(transport.requests[0].body != transport.requests[1].body);
    const auto sent = boost::json::parse(transport.requests[1].body).as_object();
    const auto& messages = sent.at("messages").as_array();
    if (c.flag == &Quirks::tools_with_tool_history) {
        CHECK(sent.at("tools").as_array().empty());
    } else if (c.flag == &Quirks::tool_result_name) {
        CHECK(messages.at(2).at("name") == "read");
    } else {
        CHECK(messages.at(3).at("role") == "assistant");
        CHECK(messages.at(4).at("role") == "user");
    }
    Provider again(chat_endpoint(), {.transport = transport, .cache = &kv});
    CHECK(again.quirks_for("m").*c.flag);
}

namespace {

// Streams a recorded body, then fails the read: a connection dropped after the reply.
class BodyThenError final : public Transport {
public:
    explicit BodyThenError(std::string body) : body_(std::move(body)) {}

    boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
    request(lol::net::Request /*request*/) override {
        co_return std::unexpected(net_error(lol::net::Code::connect, "unused"));
    }

    boost::asio::awaitable<std::expected<lol::net::Response, lol::net::Error>>
    stream(lol::net::Request /*request*/, lol::net::OnChunk on_chunk) override {
        ++calls;
        on_chunk(std::span<const char>(body_.data(), body_.size()));
        co_return std::unexpected(net_error(lol::net::Code::timeout, "idle timeout"));
    }

    int calls = 0;

private:
    std::string body_;
};

Endpoint endpoint_for(Dialect dialect) {
    auto ep = chat_endpoint();
    ep.dialect = dialect;
    return ep;
}

} // namespace

TEST_CASE("stream: a 200 that is a JSON error is that error, not a cut stream",
          "[provider][stream]") {
    FakeTransport transport;
    transport.push_fixture("vllm/text.sse");
    transport.push(response(200,
                            R"({"error":{"message":"Insufficient credits","code":402}})",
                            {{"content-type", "application/json"}}));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    REQUIRE(run(p.stream(hello(), sink)).has_value()); // one good reply first
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::stream);
    CHECK(r.error().status == 402);
    CHECK_FALSE(is_retryable(r.error()));
    CHECK(describe(r.error()).contains("Insufficient credits"));
}

TEST_CASE("stream: a 200 that is a page is broken, with its first line and type",
          "[provider][stream]") {
    FakeTransport transport;
    transport.push(
        response(200, "<html><title>Sign in</title>\n<body>…", {{"content-type", "text/html"}}));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::broken);
    INFO(r.error().message);
    CHECK(r.error().message.contains("text/html"));
    CHECK(r.error().message.contains("<title>Sign in</title>"));
    CHECK_FALSE(is_retryable(r.error()));
}

TEST_CASE("stream: a read that fails after the last event keeps the reply", "[provider][stream]") {
    struct Case {
        Dialect dialect;
        std::string_view fixture;
    };

    const auto c = GENERATE(Case{Dialect::anthropic, "anthropic/text.sse"},
                            Case{Dialect::openai_chat, "openrouter/text.sse"},
                            Case{Dialect::openai_responses, "openai/text.sse"});
    INFO(c.fixture);
    BodyThenError transport(fixture(c.fixture).body);
    Provider p(endpoint_for(c.dialect), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(text_of(*r) == "Hello from lol.");
    CHECK(transport.calls == 1);
}

TEST_CASE("stream: a chat reply is whole with its finish_reason, whatever ends the connection",
          "[provider][stream]") {
    // Failure first: a connection that broke between the finish and [DONE] cost the whole reply
    // again.
    auto body = fixture("openrouter/text.sse").body;
    body.resize(body.find("data: [DONE]"));
    BodyThenError transport(body);
    Provider p(endpoint_for(Dialect::openai_chat), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    CHECK(text_of(*r) == "Hello from lol.");
}

TEST_CASE("stream: a body cut at any byte of its last event is truncated or whole, never broken",
          "[provider][stream][slow]") {
    struct Case {
        Dialect dialect;
        std::string_view fixture;
    };

    const auto c = GENERATE(Case{Dialect::anthropic, "anthropic/text.sse"},
                            Case{Dialect::anthropic, "anthropic/tool_call.sse"},
                            Case{Dialect::openai_chat, "openrouter/text.sse"},
                            Case{Dialect::openai_chat, "zai/tool_call.sse"},
                            Case{Dialect::openai_responses, "openai/text.sse"},
                            Case{Dialect::openai_responses, "openai/tool_call.sse"});
    INFO(c.fixture);
    const auto body = fixture(c.fixture).body;
    auto trimmed = std::string_view{body};
    while (trimmed.ends_with('\n')) {
        trimmed.remove_suffix(1);
    }
    const auto last = trimmed.rfind("\n\n") + 2;
    const auto reply_of = [&](std::string_view cut_body) {
        FakeTransport transport;
        transport.push(
            response(200, std::string{cut_body}, {{"content-type", "text/event-stream"}}));
        Provider p(endpoint_for(c.dialect), {.transport = transport});
        RecordingSink sink;
        return run(p.stream(hello(), sink));
    };
    const auto whole = reply_of(body);
    REQUIRE(whole.has_value());
    // The terminal event's place: a cut that keeps its payload whole keeps the reply.
    const auto terminal_end = trimmed.size();
    for (auto cut = last; cut < body.size(); ++cut) {
        INFO(cut);
        const auto r = reply_of(std::string_view{body}.substr(0, cut));
        if (!r) {
            CHECK(r.error().kind == ErrorKind::truncated);
            CHECK(cut < terminal_end);
            continue;
        }
        // Accepted only with the stop the provider sent and the whole reply, never a part.
        CHECK(*r == *whole);
    }
}

TEST_CASE("stream: a body cut inside its first event is truncated, never a broken provider",
          "[provider][stream]") {
    // Failure first: no whole event meant "no event stream", a broken provider never retried.
    struct Case {
        Dialect dialect;
        std::string body;
    };

    const auto c = GENERATE(
        Case{Dialect::anthropic,
             "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"id\":"},
        Case{Dialect::openai_chat, "data: {\"choices\":[{\"index\":0,\"delta\":{\"cont"},
        Case{Dialect::openai_responses, "event: response.created\ndata: {\"type\":\"resp"});
    INFO(c.body);
    FakeTransport transport;
    transport.push(response(200, c.body, {{"content-type", "text/event-stream"}}));
    Provider p(endpoint_for(c.dialect), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().kind == ErrorKind::truncated);
    CHECK(is_retryable(r.error()));
}

TEST_CASE("chat decoder: two calls on index 0 with their own ids stay two calls",
          "[provider][stream]") {
    const std::string body =
        R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_a","function":{"name":"read","arguments":"{\"path\":"}}]}}]})"
        "\n\n"
        R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"arguments":"\"a\"}"}}]}}]})"
        "\n\n"
        R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_b","function":{"name":"read","arguments":{"path":"b"}}}]}}]})"
        "\n\n"
        R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"grep"}}]}}]})"
        "\n\n"
        R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"grep"}}]}}]})"
        "\n\n"
        R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]})"
        "\n\ndata: [DONE]\n\n";
    FakeTransport transport;
    transport.push(response(200, body, {{"content-type", "text/event-stream"}}));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto r = run(p.stream(hello(), sink));
    REQUIRE(r.has_value());
    std::vector<ToolCall> calls;
    for (const auto& part : r->parts) {
        if (const auto* call = std::get_if<ToolCall>(&part)) {
            calls.push_back(*call);
        }
    }
    REQUIRE(calls.size() == 2);
    CHECK(calls[0].id == "call_a");
    CHECK(calls[0].args == boost::json::parse(R"({"path":"a"})"));
    CHECK(calls[1].id == "call_b");
    CHECK(calls[1].args == boost::json::parse(R"({"path":"b"})"));
}

TEST_CASE("chat decoder: calls without an id get ids unique across turns", "[provider][stream]") {
    const std::string body =
        R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"read","arguments":"{}"}}]}}]})"
        "\n\n"
        R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]})"
        "\n\ndata: [DONE]\n\n";
    FakeTransport transport;
    transport.push(response(200, body, {{"content-type", "text/event-stream"}}));
    transport.push(response(200, body, {{"content-type", "text/event-stream"}}));
    Provider p(chat_endpoint(), {.transport = transport});
    RecordingSink sink;
    const auto first = run(p.stream(hello(), sink));
    const auto second = run(p.stream(hello(), sink));
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    const auto id = [](const Message& m) {
        for (const auto& part : m.parts) {
            if (const auto* call = std::get_if<ToolCall>(&part)) {
                return call->id;
            }
        }
        return std::string{};
    };
    CHECK_FALSE(id(*first).empty());
    CHECK(id(*first) != id(*second));
}
