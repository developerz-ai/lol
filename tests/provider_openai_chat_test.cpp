#include "lol/provider/dialect.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::provider;
using lol::provider::testing::decode_fixture;
using lol::provider::testing::must;
using lol::provider::testing::RecordingSink;
namespace strict = lol::test::strict;

namespace {

Endpoint endpoint_for(std::string name, std::string base) {
    return Endpoint{.name = std::move(name),
                    .base_url = base,
                    .key = "test-key",
                    .dialect = Dialect::openai_chat,
                    .quirks = quirks_for_host(host_of(base))};
}

Request conversation(std::string model, std::string producer) {
    return Request{
        .model = std::move(model),
        .system = "You are lol.",
        .messages =
            {Message{.role = Role::user, .parts = {Text{"read main"}}},
             Message{.role = Role::assistant,
                     .parts = {Thinking{.text = "look first"},
                               ToolCall{
                                   .id = "call_1", .name = "read", .args = {{"path", "main.cpp"}}}},
                     .provider = std::move(producer)},
             Message{.role = Role::tool,
                     .parts = {ToolResult{.call_id = "call_1", .content = "int main() {}"}}},
             Message{.role = Role::user, .parts = {Text{"thanks"}}}},
        .tools = {ToolDef{
            .name = "read", .description = "Read a file", .schema = {{"type", "object"}}}},
        .max_tokens = 8000,
        .reasoning = Reasoning::high,
        .agent = "main",
        .session_secret = "s3cret"};
}

boost::json::object body_of(const lol::net::Request& r) {
    return boost::json::parse(r.body).as_object();
}

} // namespace

TEST_CASE("chat decoder: malformed chunks and error objects become ProviderError",
          "[provider][chat]") {
    auto decoder = make_decoder(Dialect::openai_chat);
    RecordingSink sink;
    decoder->on_event("message", "{oops", sink);
    decoder->on_event("message", R"({"error":{"code":429,"message":"slow down"}})", sink);
    decoder->on_event("message", R"({"error":{"code":"1302","type":"rate_limit_error"}})", sink);
    // Words alone: it had begun to answer, so it broke (contracts § 2).
    decoder->on_event("message", R"({"error":{"message":"boom"}})", sink);
    decoder->on_event("message", R"({"choices":[{"index":0,"error":{"message":"boom"}}]})", sink);
    // A code nobody listed is the request's fault, returned at once with the server's words.
    decoder->on_event("message", R"({"error":{"message":"boom","code":"1211"}})", sink);
    decoder->on_event("message", R"({"error":{"message":"x","type":"server_error"}})", sink);
    decoder->on_event(
        "message",
        R"({"error":{"message":"x","type":"invalid_request_error","code":"context_length_exceeded"}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{"error:0",
                                                 "error:429",
                                                 "error:429",
                                                 "error:500",
                                                 "error:500",
                                                 "error:400",
                                                 "error:500",
                                                 "error:413"});
}

TEST_CASE("chat decoder: a stream without finish_reason never claims a stop", "[provider][chat]") {
    const auto lines = decode_fixture(Dialect::openai_chat, "vllm/truncated.sse");
    CHECK(lines == std::vector<std::string>{"text:Hello", "text: fr"});
}

TEST_CASE("chat encoder golden request: OpenRouter + Claude", "[provider][chat]") {
    auto ep = endpoint_for("openrouter", "https://openrouter.ai/api/v1");
    ep.openrouter_routing = {{"order", boost::json::array{"anthropic"}}};
    const auto r = encode_openai_chat(ep, conversation("anthropic/claude-test", "openrouter"));
    CHECK(r.url == "https://openrouter.ai/api/v1/chat/completions");
    CHECK(lol::net::find_header(r.headers, "authorization") == "Bearer test-key");
    const auto want = boost::json::parse(R"({
      "model": "anthropic/claude-test", "stream": true, "max_tokens": 8000,
      "stream_options": {"include_usage": true},
      "messages": [
        {"role": "system", "content": [{"type": "text", "text": "You are lol.",
                                        "cache_control": {"type": "ephemeral"}}]},
        {"role": "user", "content": [{"type": "text", "text": "read main",
                                      "cache_control": {"type": "ephemeral"}}]},
        {"role": "assistant", "content": null, "tool_calls": [
          {"id": "call_1", "type": "function",
           "function": {"name": "read", "arguments": "{\"path\":\"main.cpp\"}"}}]},
        {"role": "tool", "tool_call_id": "call_1", "content": "int main() {}"},
        {"role": "user", "content": [{"type": "text", "text": "thanks",
                                      "cache_control": {"type": "ephemeral"}}]}
      ],
      "tools": [{"type": "function", "function": {"name": "read", "description": "Read a file",
                                                  "parameters": {"type": "object"}}}],
      "reasoning": {"effort": "high"},
      "provider": {"order": ["anthropic"], "require_parameters": true}
    })");
    const auto body = body_of(r);
    INFO(boost::json::serialize(body));
    CHECK(body == want.as_object());
}

TEST_CASE("chat encoder: z.ai replays its own reasoning, drops others'", "[provider][chat]") {
    const auto ep = endpoint_for("zai", "https://api.z.ai/api/coding/paas/v4");
    auto req = conversation("glm-test", "zai");
    req.reasoning = Reasoning::medium;
    auto own = body_of(encode_openai_chat(ep, req));
    // GLM before 5.4 clears past reasoning unless told not to, and with it the cached prefix.
    CHECK(own.at("thinking") == boost::json::parse(R"({"type":"enabled","clear_thinking":false})"));
    CHECK(own.at("reasoning_effort") == "high"); // there is no medium, and unsaid it is max
    CHECK(own.at("messages").as_array()[2].at("reasoning_content") == "look first");

    auto other = body_of(encode_openai_chat(ep, conversation("glm-test", "openrouter")));
    CHECK_FALSE(other.at("messages").as_array()[2].as_object().contains("reasoning_content"));

    auto off = conversation("glm-test", "zai");
    off.reasoning = Reasoning::off;
    const auto unthinking = body_of(encode_openai_chat(ep, off));
    CHECK(unthinking.at("thinking") == boost::json::parse(R"({"type":"disabled"})"));
    CHECK_FALSE(unthinking.contains("reasoning_effort"));
}

TEST_CASE("chat encoder: a GLM that always thinks is told the least, not to stop",
          "[provider][chat]") {
    // Failure first: z.ai documents that these "cannot be disabled", and a level left out is max.
    for (const auto* model : {"glm-5.4", "glm-5.3", "glm-5.3-flash"}) {
        CAPTURE(model);
        const std::string base = "https://api.z.ai/api/paas/v4";
        auto ep = endpoint_for("zai", base);
        ep.quirks = quirks_for_model(ep.quirks, host_of(base), model);
        auto off = conversation(model, "zai");
        off.reasoning = Reasoning::off;
        const auto body = body_of(encode_openai_chat(ep, off));
        CHECK(body.at("thinking") ==
              boost::json::parse(R"({"type":"enabled","clear_thinking":false})"));
        REQUIRE(body.contains("reasoning_effort"));
        CHECK(body.at("reasoning_effort") == "low");
        // The reasoning of the turns before is part of what is cached.
        CHECK(body.at("messages").as_array()[2].at("reasoning_content") == "look first");
    }
}

TEST_CASE("chat encoder: a DeepSeek history has reasoning on every turn, whoever wrote it",
          "[provider][chat]") {
    // Failure first: after a switch from another model every request was a 400, "The
    // reasoning_content in the thinking mode must be passed back to the API".
    const auto ep = endpoint_for("deepseek", "https://api.deepseek.com");
    auto req = conversation("deepseek-test", "anthropic"); // written by Claude
    req.messages.push_back(
        Message{.role = Role::assistant, .parts = {Text{"welcome"}}, .provider = "deepseek"});
    const auto body = body_of(encode_openai_chat(ep, req));
    const auto& messages = body.at("messages").as_array();
    CHECK(messages[2].at("reasoning_content") == " "); // the least the API takes
    CHECK(messages[5].at("reasoning_content") == " ");
    CHECK(body.at("reasoning_effort") == "high");
    CHECK(body.at("thinking") == boost::json::parse(R"({"type":"enabled"})"));

    req.reasoning = Reasoning::off; // said so: nothing to pass back
    const auto off = body_of(encode_openai_chat(ep, req));
    CHECK_FALSE(off.at("messages").as_array()[2].as_object().contains("reasoning_content"));
}

TEST_CASE("chat: OpenRouter's signed reasoning goes back as it came", "[provider][chat]") {
    using lol::provider::testing::fixture;
    auto decoder = make_decoder(Dialect::openai_chat);
    Assembler assembler;
    lol::net::SseParser parser;
    const auto recorded = fixture("openrouter/reasoning_details.sse");
    parser.feed(std::string_view{recorded.body});
    for (auto next = parser.next(); next && next->has_value(); next = parser.next()) {
        const auto& event = must(*next);
        decoder->on_event(event.event, event.data, assembler);
    }
    auto reply = assembler.take();
    reply.provider = "openrouter";
    REQUIRE(reply.parts.size() == 2); // the signature joined the thinking before the call
    CHECK(std::get<Thinking>(reply.parts[0]).text == "Plan: read it.");
    CHECK(std::holds_alternative<ToolCall>(reply.parts[1]));

    Request req{.model = "openai/gpt-test",
                .messages = {Message{.role = Role::user, .parts = {Text{"read a"}}},
                             reply,
                             Message{.role = Role::tool,
                                     .parts = {ToolResult{.call_id = "call_1", .content = "x"}}}},
                .max_tokens = 10};
    const auto ep = endpoint_for("openrouter", "https://openrouter.ai/api/v1");
    const auto body = body_of(encode_openai_chat(ep, req));
    const auto& sent = body.at("messages").as_array()[1].as_object();
    CHECK(sent.at("reasoning_details") == boost::json::parse(R"([
      {"type": "reasoning.summary", "summary": "Plan: read it.",
       "format": "openai-responses-v1", "index": 0},
      {"type": "reasoning.encrypted", "data": "gAAAAB", "id": "rs_1",
       "format": "openai-responses-v1", "index": 1}])"));
    CHECK_FALSE(sent.contains("reasoning_content")); // said once

    // Claude, the next model at the same provider, speaks the other format: no signature of its.
    auto claude = ep;
    claude.dialect = Dialect::anthropic;
    req.model = "anthropic/claude-test";
    CHECK_FALSE(encode_anthropic(claude, req).body.contains("\"thinking\""));
}

TEST_CASE("chat: two signed thoughts without an index stay two", "[provider][chat]") {
    // Failure first: their text was joined under the second one's id and signature.
    auto decoder = make_decoder(Dialect::openai_chat);
    Assembler assembler;
    const auto say = [&](std::string_view piece) {
        decoder->on_event(
            "",
            std::format(R"({{"choices":[{{"index":0,"delta":{{"reasoning_details":[{}]}}}}]}})",
                        piece),
            assembler);
    };
    say(R"({"type":"reasoning.text","id":"t1","text":"One, "})");
    say(R"({"type":"reasoning.text","id":null,"text":"still one."})");
    say(R"({"type":"reasoning.text","id":"t1","signature":"s1"})");
    say(R"({"type":"reasoning.text","id":"t2","text":"Two.","signature":"s2"})");
    decoder->on_event(
        "",
        R"({"choices":[{"index":0,"delta":{"content":"Done."},"finish_reason":"stop"}]})",
        assembler);
    const auto reply = assembler.take();
    const auto thinking = std::ranges::find_if(
        reply.parts, [](const Part& p) { return std::holds_alternative<Thinking>(p); });
    REQUIRE(thinking != reply.parts.end());
    CHECK(boost::json::parse(std::get<Thinking>(*thinking).signature) == boost::json::parse(R"([
      {"type": "reasoning.text", "id": "t1", "text": "One, still one.", "signature": "s1"},
      {"type": "reasoning.text", "id": "t2", "text": "Two.", "signature": "s2"}])"));
}

TEST_CASE("chat decoder: a finish that says the vendor failed is no finish", "[provider][chat]") {
    // Failure first: "network_error" read as the model's last word, and the run went on with
    // half a reply.
    for (const auto* name : {"zai/network_error.sse", "openrouter/choice_error.sse"}) {
        CAPTURE(name);
        const auto lines = decode_fixture(Dialect::openai_chat, name);
        CHECK(std::ranges::find(lines, "error:502") != lines.end());
        CHECK(std::ranges::none_of(lines, [](const auto& l) { return l.starts_with("stop:"); }));
    }
    const auto finish = [](std::string_view reason) {
        auto decoder = make_decoder(Dialect::openai_chat);
        RecordingSink sink;
        decoder->on_event(
            "message",
            std::format(R"({{"choices":[{{"index":0,"delta":{{}},"finish_reason":"{}"}}]}})",
                        reason),
            sink);
        return sink.lines.back();
    };
    CHECK(finish("insufficient_system_resource") == "error:502"); // DeepSeek
    CHECK(finish("model_context_window_exceeded") == "stop:max_tokens");
    CHECK(finish("abort") == "error:502");              // vLLM: its engine was paused or went down
    CHECK(finish("repetition") == "stop:max_tokens");   // vLLM: the model repeated itself
    CHECK(finish("model_length") == "stop:max_tokens"); // Mistral
    CHECK(finish("sensitive") == "stop:refusal");
}

TEST_CASE("chat encoder: api.openai.com spelling", "[provider][chat]") {
    const auto ep = endpoint_for("openai", "https://api.openai.com/v1");
    const auto body = body_of(encode_openai_chat(ep, conversation("gpt-test", "openai")));
    CHECK(body.at("max_completion_tokens") == 8000);
    CHECK_FALSE(body.contains("max_tokens"));
    CHECK(body.at("reasoning_effort") == "high");
    CHECK(body.at("prompt_cache_key") == "5d87f453769cd530caf0f856cae3c5ce:main");
    CHECK(body.at("messages").as_array()[0].at("role") == "developer");
    CHECK_FALSE(body.contains("provider"));
}

TEST_CASE("chat encoder: every compat flag", "[provider][chat]") {
    auto ep = endpoint_for("local", "http://localhost:8000/v1");
    ep.quirks.usage_in_streaming = false;
    ep.quirks.tool_result_name = true;
    ep.quirks.assistant_after_tool_result = true;
    ep.quirks.tools_with_tool_history = true;
    ep.quirks.thinking = ThinkingFormat::qwen;
    auto req = conversation("qwen-test", "local");
    req.tools.clear();
    req.messages.insert(req.messages.begin() + 1,
                        Message{.role = Role::system, .parts = {Text{"note: tests are slow"}}});
    req.messages.push_back(Message{.role = Role::tool,
                                   .parts = {ToolResult{.call_id = "call_1", .content = "again"},
                                             Image{.media_type = "image/png", .base64 = "AAA"}}});

    const auto body = body_of(encode_openai_chat(ep, req));
    CHECK_FALSE(body.contains("stream_options"));
    CHECK(body.at("tools") == boost::json::array{});
    CHECK(body.at("enable_thinking") == true);
    const auto& m = body.at("messages").as_array();
    REQUIRE(m.size() == 9);
    CHECK(m[2] == boost::json::parse(R"({"role":"user","content":"note: tests are slow"})"));
    CHECK(m[3].at("content") == ""); // non-null on a tool-call-only turn
    CHECK(m[4].at("name") == "read");
    CHECK(m[5] == boost::json::parse(R"({"role":"assistant","content":"Tool results received."})"));
    CHECK(m[6].at("content") == "thanks");
    CHECK(m[7].at("tool_call_id") == "call_1");
    CHECK(m[8].at("role") == "user"); // the tool's image follows as a user turn
    CHECK(m[8].at("content").as_array()[0].at("image_url").at("url") ==
          "data:image/png;base64,AAA");
}

TEST_CASE("chat encoder: a result is named after its own call, where each reply numbers from 0",
          "[provider][chat]") {
    // Failure first: the second result had the name of the first reply's call.
    Request req{.model = "m"};
    for (const auto* name : {"read", "grep"}) {
        req.messages.push_back(
            Message{.role = Role::assistant, .parts = {ToolCall{.id = "call_0", .name = name}}});
        req.messages.push_back(Message{
            .role = Role::tool, .parts = {ToolResult{.call_id = "call_0", .content = "ok"}}});
    }
    Endpoint ep{.name = "vllm", .base_url = "http://localhost:8000/v1"};
    ep.quirks.tool_result_name = true;
    const auto body = boost::json::parse(encode_openai_chat(ep, req).body);
    CHECK(body.at("messages").at(1).at("name") == "read");
    CHECK(body.at("messages").at(3).at("name") == "grep");
}

TEST_CASE("chat encoder: two calls of one id in a turn: each result has the id and name of its own",
          "[provider][chat]") {
    // Failure first: both results were named `grep`, the first one's id was that of `read`.
    const std::string model = GENERATE("moonshotai/kimi-k3", "anthropic/claude-opus-4.6");
    CAPTURE(model);
    const Request req{
        .model = model,
        .messages = {Message{.role = Role::assistant,
                             .parts = {ToolCall{.id = "call_0", .name = "read"},
                                       ToolCall{.id = "call_0", .name = "grep"}}},
                     Message{.role = Role::tool,
                             .parts = {ToolResult{.call_id = "call_0", .content = "a file"},
                                       ToolResult{.call_id = "call_0", .content = "a match"}}}}};
    auto ep = endpoint_for("openrouter", "https://openrouter.ai/api/v1");
    ep.quirks.tool_result_name = true;
    const auto m = body_of(encode_openai_chat(ep, req)).at("messages").as_array();
    REQUIRE(m.size() == 3);
    for (const std::size_t nth : {0U, 1U}) {
        const auto& call = m.at(0).at("tool_calls").at(nth);
        CHECK(m.at(nth + 1).at("tool_call_id") == call.at("id"));
        CHECK(m.at(nth + 1).at("name") == call.at("function").at("name"));
    }
}

TEST_CASE("chat encoder: user images use image_url parts; bad args go back inside an object",
          "[provider][chat]") {
    const auto ep = endpoint_for("vllm", "http://127.0.0.1:8000/v1");
    Request req{
        .model = "m",
        .messages = {Message{.role = Role::user,
                             .parts = {Text{"what is this"},
                                       Image{.media_type = "image/jpeg", .base64 = "B"}}},
                     Message{.role = Role::assistant,
                             .parts = {ToolCall{.id = "c", .name = "bash", .raw_args = "{bad"}}}}};
    const auto body = body_of(encode_openai_chat(ep, req));
    const auto& m = body.at("messages").as_array();
    CHECK(m[0].at("content").as_array()[1].at("image_url").at("url") == "data:image/jpeg;base64,B");
    CHECK(m[1].at("tool_calls").as_array()[0].at("function").at("arguments") ==
          R"({"INVALID_JSON":"{bad"})");
}

TEST_CASE("openai encoders: a call that no server could read refuses no later request",
          "[provider][chat][responses]") {
    // Failure first: the text went back as it came, a server that reads it (llama.cpp, older vLLM)
    // answered 400 or 500, and so it did to every request after that.
    const auto dialect = GENERATE(Dialect::openai_chat, Dialect::openai_responses);
    const auto wire = dialect == Dialect::openai_chat ? strict::Wire::openai_chat
                                                      : strict::Wire::openai_responses;
    CAPTURE(to_string(dialect));
    auto ep = endpoint_for("llama", "http://127.0.0.1:8080/v1");
    ep.dialect = dialect;
    Request req{.model = "m", .messages = {Message{.role = Role::user, .parts = {Text{"go"}}}}};
    std::string before;
    int n = 0;
    for (const std::string raw :
         {"{\"path\": \"a", " ", "[1]", "\"{\\\"path\\\": 1}\"", "not json \x02 \xFF"}) {
        CAPTURE(raw);
        const auto id = std::format("call_{}", ++n);
        // As the store keeps it, so a session of an older lol is cured too.
        const Message call{.role = Role::assistant,
                           .parts = {ToolCall{.id = id, .name = "read", .raw_args = raw}},
                           .provider = "llama"};
        const auto stored = message_from_json(to_json(call));
        REQUIRE(stored.has_value());
        req.messages.push_back(*stored);
        req.messages.push_back(
            Message{.role = Role::tool, .parts = {ToolResult{.call_id = id, .content = "no"}}});
        const auto body = encode(ep, req).body;
        const auto refusal = strict::check(wire, body);
        INFO(refusal.value_or(strict::Refusal{}).body);
        CHECK_FALSE(refusal.has_value());
        // The next request repeats this one: the prompt cache is keyed by it.
        CHECK(body.starts_with(before));
        before = body.substr(0, body.find("]", body.rfind("\"no\"")));
    }
}

TEST_CASE("chat encoder: Claude gets the call ids of another model as it takes them",
          "[provider][chat]") {
    // Failure first: Kimi to Claude, both at OpenRouter, "Provider returned error" (400) for every
    // request from then on (cline/cline#8942).
    const auto ids_for = [](std::string model) {
        Request req{.model = std::move(model),
                    .messages = {Message{.role = Role::user, .parts = {Text{"go"}}}}};
        for (const std::string id : {"functions.glob:0", "call_0", "call_0"}) {
            req.messages.push_back(Message{.role = Role::assistant,
                                           .parts = {ToolCall{.id = id, .name = "glob"}},
                                           .model = "moonshotai/kimi-k3",
                                           .provider = "openrouter"});
            req.messages.push_back(
                Message{.role = Role::tool, .parts = {ToolResult{.call_id = id, .content = "a"}}});
        }
        const auto sent =
            encode_openai_chat(endpoint_for("openrouter", "https://openrouter.ai/api/v1"), req);
        const auto refusal = strict::check(strict::Wire::openai_chat, sent.body);
        INFO(refusal.value_or(strict::Refusal{}).body);
        CHECK_FALSE(refusal.has_value());
        const auto body = body_of(sent);
        std::vector<std::string> ids;
        for (const std::size_t at : {1U, 3U, 5U}) {
            const auto& id = body.at("messages").at(at).at("tool_calls").at(0).at("id");
            CHECK(body.at("messages").at(at + 1).at("tool_call_id") == id);
            ids.emplace_back(id.as_string());
        }
        return ids;
    };
    CHECK(ids_for("anthropic/claude-opus-4.6") ==
          std::vector<std::string>{"functions_glob_0", "call_0", "call_0_2"});
    CHECK(ids_for("moonshotai/kimi-k3") ==
          std::vector<std::string>{"functions.glob:0", "call_0", "call_0"});
}

TEST_CASE("encoders: a tool name no server takes back is sent as one it takes",
          "[provider][chat][responses][anthropic]") {
    // Failure first: "string does not match pattern", for this request and every later one.
    const auto dialect =
        GENERATE(Dialect::openai_chat, Dialect::openai_responses, Dialect::anthropic);
    CAPTURE(to_string(dialect));
    auto ep = endpoint_for("here", "https://llm.example.test/v1");
    ep.dialect = dialect;
    ep.quirks.tool_result_name = true;

    struct Case {
        std::string called;
        std::string sent;
    };

    for (const auto& c : {Case{"multi_tool_use.parallel", "batch"}, // which it is, for lol
                          Case{"functions.read", "read"},
                          Case{"read file\n", "read_file_"},
                          Case{"", "unnamed"},
                          Case{std::string(70, 'n'), std::string(64, 'n')},
                          Case{"read", "read"}}) {
        CAPTURE(c.called);
        const Request req{
            .model = "claude-opus-4-6",
            .messages = {
                Message{.role = Role::user, .parts = {Text{"go"}}},
                Message{.role = Role::assistant, .parts = {ToolCall{.id = "a", .name = c.called}}},
                Message{.role = Role::tool,
                        .parts = {ToolResult{.call_id = "a", .content = "unknown tool"}}}}};
        const auto sent = encode(ep, req);
        const auto refusal = strict::check(must(strict::wire_of("POST", sent.url)), sent.body);
        INFO(refusal.value_or(strict::Refusal{}).body);
        CHECK_FALSE(refusal.has_value());
        CHECK(sent.body.contains(std::format(R"("name":"{}")", c.sent)));
        if (dialect == Dialect::openai_chat) {
            CHECK(body_of(sent).at("messages").at(2).at("name").as_string() == c.sent);
        }
    }
}

TEST_CASE("chat decoder: calls of one reply that share an id are calls of their own",
          "[provider][chat]") {
    // Failure first: both calls' arguments ran into one, which no tool could read.
    const auto calls_of = [](const std::vector<std::string>& deltas) {
        auto decoder = make_decoder(Dialect::openai_chat);
        Assembler assembler;
        for (const auto& delta : deltas) {
            decoder->on_event(
                "message",
                std::format(R"({{"choices":[{{"index":0,"delta":{{"tool_calls":[{}]}}}}]}})",
                            delta),
                assembler);
        }
        decoder->finish(assembler);
        std::vector<ToolCall> calls;
        for (const auto& part : assembler.take().parts) {
            calls.push_back(std::get<ToolCall>(part));
        }
        return calls;
    };
    const auto two = calls_of(
        {R"({"index":0,"id":"call_0","function":{"name":"read","arguments":"{\"path\":"}})",
         R"({"index":1,"id":"call_0","function":{"name":"grep","arguments":"{\"pattern\":"}})",
         R"({"index":0,"function":{"arguments":"\"a\"}"}})",
         R"({"index":1,"id":"call_0","function":{"arguments":"\"b\"}"}})"});
    REQUIRE(two.size() == 2);
    CHECK(two[0].id == "call_0");
    CHECK(two[1].id != "call_0");
    CHECK(two[0].args == boost::json::parse(R"({"path":"a"})"));
    CHECK(two[1].name == "grep");
    CHECK(two[1].args == boost::json::parse(R"({"pattern":"b"})"));

    // A piece on a new index that names no tool goes on with the call of its id.
    const auto one = calls_of(
        {R"({"index":0,"id":"call_7","function":{"name":"read","arguments":"{\"path\":"}})",
         R"({"index":1,"id":"call_7","function":{"arguments":"\"a\"}"}})"});
    REQUIRE(one.size() == 1);
    CHECK(one[0].args == boost::json::parse(R"({"path":"a"})"));

    // Another id on an index is another call, also where lol gave the one before it an id of its
    // own: that the id was taken, or came late, or not at all, changes nothing about the wire's.
    const auto three = calls_of(
        {R"({"index":0,"id":"a","function":{"name":"read","arguments":"{\"path\":\"x\"}"}})",
         R"({"index":1,"id":"a","function":{"name":"grep","arguments":"{\"pattern\":"}})",
         R"({"index":1,"id":"a","function":{"arguments":"\"y\"}"}})",
         R"({"index":1,"id":"b","function":{"name":"glob","arguments":"{\"pattern\":\"z\"}"}})"});
    REQUIRE(three.size() == 3);
    CHECK(three[1].name == "grep");
    CHECK(three[1].args == boost::json::parse(R"({"pattern":"y"})"));
    CHECK(three[2].id == "b");
    CHECK(three[2].name == "glob");
    CHECK(three[2].args == boost::json::parse(R"({"pattern":"z"})"));
    const auto late = calls_of(
        {R"({"index":0,"function":{"name":"read","arguments":""}})",
         R"({"index":0,"id":"a","function":{"arguments":"{\"path\":\"x\"}"}})",
         R"({"index":0,"id":"b","function":{"name":"grep","arguments":"{\"pattern\":\"y\"}"}})"});
    REQUIRE(late.size() == 2);
    CHECK(late[0].args == boost::json::parse(R"({"path":"x"})"));
    CHECK(late[1].name == "grep");
}

TEST_CASE("chat decoder: tool calls assemble by index across providers", "[provider][chat]") {
    CHECK(decode_fixture(Dialect::openai_chat, "zai/tool_call.sse") ==
          std::vector<std::string>{"text:Reading it.",
                                   "tool_start:call_-8251:read",
                                   R"(tool_args:call_-8251:{"path":"src/main.cpp"})",
                                   "tool_end:call_-8251",
                                   "stop:tool_use",
                                   "usage:20/15/0/0"});
    const auto parallel =
        decode_fixture(Dialect::openai_chat, "openrouter/parallel_tool_calls.sse");
    CHECK(parallel == std::vector<std::string>{"tool_start:call_or_2:read",
                                               "tool_start:call_or_3:grep",
                                               R"(tool_args:call_or_2:{"path":"a.txt"})",
                                               R"(tool_args:call_or_3:{"pattern":)",
                                               R"(tool_args:call_or_3:"TODO"})",
                                               "tool_end:call_or_2",
                                               "tool_end:call_or_3",
                                               "stop:tool_use",
                                               "usage:30/25/0/0"});
}

TEST_CASE("chat decoder: cached tokens are split out of prompt_tokens", "[provider][chat]") {
    for (const auto* f :
         {"openrouter/text.sse", "zai/text.sse", "deepseek/text.sse", "vllm/text.sse"}) {
        CAPTURE(f);
        const auto lines = decode_fixture(Dialect::openai_chat, f);
        CHECK(std::ranges::find(lines, "usage:12/5/100/0") != lines.end());
    }
}

TEST_CASE("chat decoder: what Alibaba wrote to its cache is no plain input", "[provider][chat]") {
    // Failure first: read as uncached input, a quarter under what is billed.
    const auto lines = decode_fixture(Dialect::openai_chat, "dashscope/cache_write.sse");
    CHECK(std::ranges::contains(lines, "usage:12/5/1024/1983"));
}

TEST_CASE("chat decoder: reasoning arrives as reasoning or reasoning_content", "[provider][chat]") {
    for (const auto* f : {"openrouter/thinking.sse",
                          "zai/thinking.sse",
                          "deepseek/thinking.sse",
                          "vllm/thinking.sse"}) {
        CAPTURE(f);
        const auto lines = decode_fixture(Dialect::openai_chat, f);
        CHECK(std::ranges::find(lines, "thinking:Plan: :") != lines.end());
        CHECK(std::ranges::find(lines, "text:42") != lines.end());
    }
}

TEST_CASE("chat decoder: an error mid-stream", "[provider][chat]") {
    const auto lines = decode_fixture(Dialect::openai_chat, "openrouter/error.sse");
    CHECK(lines.back() == "error:502");
}

TEST_CASE("chat decoder: a cut-off call stops on length, a refusal stops as refusal",
          "[provider][chat]") {
    auto decoder = make_decoder(Dialect::openai_chat);
    RecordingSink cut;
    decoder->on_event(
        "message",
        R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"c1","function":{"name":"read","arguments":"{\"pa"}}]}}]})",
        cut);
    decoder->on_event(
        "message", R"({"choices":[{"index":0,"delta":{},"finish_reason":"length"}]})", cut);
    CHECK(cut.lines.back() == "stop:max_tokens");

    auto refusing = make_decoder(Dialect::openai_chat);
    RecordingSink no;
    refusing->on_event("message",
                       R"({"choices":[{"index":0,"delta":{"refusal":"I can't help with that."}}]})",
                       no);
    refusing->on_event(
        "message", R"({"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]})", no);
    CHECK(no.lines == std::vector<std::string>{"text:I can't help with that.", "stop:refusal"});
}

TEST_CASE("chat encoder: tool images follow the whole run of tool replies", "[provider][chat]") {
    const auto ep = endpoint_for("vllm", "http://127.0.0.1:8000/v1");
    Request req{.model = "m",
                .messages = {Message{.role = Role::assistant,
                                     .parts = {ToolCall{.id = "a", .name = "shot"},
                                               ToolCall{.id = "b", .name = "read"}}},
                             Message{.role = Role::tool,
                                     .parts = {ToolResult{.call_id = "a", .content = "png"},
                                               Image{.media_type = "image/png", .base64 = "P"}}},
                             Message{.role = Role::tool,
                                     .parts = {ToolResult{.call_id = "b", .content = "text"}}}}};
    const auto body = body_of(encode_openai_chat(ep, req));
    const auto& m = body.at("messages").as_array();
    REQUIRE(m.size() == 4);
    CHECK(m[1].at("role") == "tool");
    CHECK(m[2].at("role") == "tool");
    CHECK(m[2].at("tool_call_id") == "b");
    CHECK(m[3].at("role") == "user");
    CHECK(m[3].at("content").as_array()[0].at("image_url").at("url") == "data:image/png;base64,P");
}

TEST_CASE("chat decoder: the legacy function_call delta is a tool call", "[provider][chat]") {
    auto decoder = make_decoder(Dialect::openai_chat);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"choices":[{"index":0,"delta":{"function_call":{"name":"read","arguments":"{\"path\":"}}}]})",
        sink);
    decoder->on_event(
        "", R"({"choices":[{"index":0,"delta":{"function_call":{"arguments":"\"a\"}"}}}]})", sink);
    decoder->on_event(
        "", R"({"choices":[{"index":0,"delta":{},"finish_reason":"function_call"}]})", sink);
    decoder->finish(sink);
    const auto starts = std::ranges::count_if(
        sink.lines, [](const std::string& l) { return l.starts_with("tool_start:"); });
    CHECK(starts == 1);
    CHECK(std::ranges::find(sink.lines, "stop:tool_use") != sink.lines.end());
}

TEST_CASE("chat decoder: hostile token counts never overflow", "[provider][chat]") {
    auto decoder = make_decoder(Dialect::openai_chat);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"choices":[],"usage":{"prompt_tokens":9223372036854775807,"completion_tokens":1,"prompt_cache_hit_tokens":-1}})",
        sink);
    CHECK(std::ranges::find(sink.lines, "usage:9223372036854775807/1/0/0") != sink.lines.end());
}

TEST_CASE("chat encoder: Claude's cache mark sits on a tool result that ends the history",
          "[provider][chat]") {
    auto ep = endpoint_for("openrouter", "https://openrouter.ai/api/v1");
    auto req = conversation("anthropic/claude-test", "openrouter");
    req.messages.pop_back(); // ends in the tool result: a tool loop's step
    const auto body = body_of(encode_openai_chat(ep, req));
    const auto& messages = body.at("messages").as_array();
    const auto& tool = messages.back().as_object();
    CHECK(tool.at("role") == "tool");
    CHECK(tool.at("content") == boost::json::parse(R"([{"type": "text", "text": "int main() {}",
                                                       "cache_control": {"type": "ephemeral"}}])"));
    // And where the request before this one ended, so its entry is found from here.
    CHECK(messages[1].at("content") == boost::json::parse(R"([{"type": "text", "text": "read main",
                                  "cache_control": {"type": "ephemeral"}}])"));
}

TEST_CASE("chat decoder: content as typed parts is text", "[provider][chat]") {
    auto decoder = make_decoder(Dialect::openai_chat);
    RecordingSink sink;
    decoder->on_event(
        "message",
        R"({"choices":[{"index":0,"delta":{"content":[{"type":"text","text":"Hel"},{"type":"image_url"},{"type":"text","text":"lo"}]}}]})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{"text:Hel", "text:lo"});
}

TEST_CASE("chat decoder: calls are keyed by index; a late id and name are the call's own",
          "[provider][chat]") {
    const auto starts = [](const std::vector<std::string>& chunks) {
        auto decoder = make_decoder(Dialect::openai_chat);
        RecordingSink sink;
        for (const auto& c : chunks) {
            decoder->on_event("", c, sink);
        }
        decoder->on_event(
            "", R"({"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]})", sink);
        decoder->finish(sink);
        std::vector<std::string> out;
        std::ranges::copy_if(sink.lines, std::back_inserter(out), [](const std::string& l) {
            return l.starts_with("tool_start:") || l.starts_with("tool_args:");
        });
        return out;
    };
    // A late id and the name said again, before or after the arguments are whole: one call.
    const auto mid = starts(
        {R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"read","arguments":"{\"path\":"}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_9","function":{"name":"read","arguments":"\"a\"}"}}]}}]})"});
    REQUIRE(mid.size() == 3);
    CHECK(mid[0].ends_with(":read"));
    const auto after = starts(
        {R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"read","arguments":"{\"path\":\"a\"}"}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_9","function":{"name":"read"}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_9","function":{"arguments":""}}]}}]})"});
    REQUIRE(after.size() == 2);
    CHECK(after[1].ends_with(R"({"path":"a"})"));
    // A new index is a new call.
    const auto two = starts(
        {R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"read","arguments":{"path":"a"}}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":1,"id":"call_2","function":{"name":"grep","arguments":{"pattern":"x"}}}]}}]})"});
    REQUIRE(two.size() == 4);
    CHECK(two[2] == "tool_start:call_2:grep");
    CHECK(two[3] == R"(tool_args:call_2:{"pattern":"x"})");
}
