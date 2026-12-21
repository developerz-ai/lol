#include "lol/provider/dialect.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

using namespace lol::provider;
using lol::provider::testing::decode_fixture;
using lol::provider::testing::RecordingSink;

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
    // Nothing names a busy or broken server: the request's fault, returned at once with its words.
    decoder->on_event("message", R"({"error":{"message":"boom"}})", sink);
    decoder->on_event("message", R"({"error":{"message":"x","type":"server_error"}})", sink);
    decoder->on_event(
        "message",
        R"({"error":{"message":"x","type":"invalid_request_error","code":"context_length_exceeded"}})",
        sink);
    CHECK(sink.lines ==
          std::vector<std::string>{
              "error:0", "error:429", "error:429", "error:400", "error:500", "error:413"});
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
        {"role": "user", "content": "read main"},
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
    auto own = body_of(encode_openai_chat(ep, conversation("glm-test", "zai")));
    CHECK(own.at("thinking") == boost::json::parse(R"({"type":"enabled"})"));
    CHECK(own.at("messages").as_array()[2].at("reasoning_content") == "look first");

    auto other = body_of(encode_openai_chat(ep, conversation("glm-test", "openrouter")));
    CHECK_FALSE(other.at("messages").as_array()[2].as_object().contains("reasoning_content"));

    auto off = conversation("glm-test", "zai");
    off.reasoning = Reasoning::off;
    CHECK(body_of(encode_openai_chat(ep, off)).at("thinking") ==
          boost::json::parse(R"({"type":"disabled"})"));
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

TEST_CASE("chat encoder: user images use image_url parts; bad args go back verbatim",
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
    CHECK(m[1].at("tool_calls").as_array()[0].at("function").at("arguments") == "{bad");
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
    CHECK(messages[1].at("content") == "read main"); // the first user turn stays plain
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

TEST_CASE("chat decoder: a named call after an id-less one with whole arguments is a new call",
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
    // Failure first: grep's arguments were appended to read's, one call with invalid arguments.
    const auto two = starts(
        {R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"read","arguments":{"path":"a"}}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_2","function":{"name":"grep","arguments":{"pattern":"x"}}}]}}]})"});
    REQUIRE(two.size() == 4);
    CHECK(two[0].ends_with(":read"));
    CHECK(two[1].ends_with(R"({"path":"a"})"));
    CHECK(two[2] == "tool_start:call_2:grep");
    CHECK(two[3] == R"(tool_args:call_2:{"pattern":"x"})");
    // A late id for the same call, its name said again, arguments not yet whole: still one call.
    const auto one = starts(
        {R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"read","arguments":"{\"path\":"}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_9","function":{"name":"read","arguments":"\"a\"}"}}]}}]})"});
    REQUIRE(one.size() == 3);
    CHECK(one[0].ends_with(":read"));
    // Its late id and name said again after whole arguments, and nothing more: still one call.
    const auto late = starts(
        {R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"read","arguments":"{\"path\":\"a\"}"}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_9","function":{"name":"read"}}]}}]})"});
    REQUIRE(late.size() == 2);
    CHECK(late[0].ends_with(":read"));
    CHECK(late[1].ends_with(R"({"path":"a"})"));
    // The same header followed by arguments: the next call, under the id it was given.
    const auto next = starts(
        {R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"name":"read","arguments":"{\"path\":\"a\"}"}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_9","function":{"name":"read"}}]}}]})",
         R"({"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"arguments":"{\"path\":\"b\"}"}}]}}]})"});
    REQUIRE(next.size() == 4);
    CHECK(next[2] == "tool_start:call_9:read");
    CHECK(next[3] == R"(tool_args:call_9:{"path":"b"})");
}
