#include "lol/provider/dialect.hpp"
#include "lol/provider/error.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::provider;
using lol::provider::testing::RecordingSink;
namespace strict = lol::test::strict;

namespace {

Endpoint anthropic_endpoint() {
    return Endpoint{.name = "anthropic",
                    .base_url = "https://api.anthropic.com",
                    .key = "test-key",
                    .dialect = Dialect::anthropic};
}

Request conversation() {
    return Request{
        .model = "claude-test",
        .system = "You are lol.",
        .messages = {Message{.role = Role::user, .parts = {Text{"read main"}}},
                     Message{.role = Role::assistant,
                             .parts = {Thinking{.text = "look first", .signature = "sig-a"},
                                       Text{""},
                                       ToolCall{.id = "toolu_1",
                                                .name = "read",
                                                .args = {{"path", "main.cpp"}}}},
                             .provider = "anthropic"},
                     Message{.role = Role::tool,
                             .parts = {ToolResult{.call_id = "toolu_1", .content = "int main() {}"},
                                       Image{.media_type = "image/png", .base64 = "AAA"}}},
                     Message{.role = Role::user, .parts = {Text{"thanks"}}}},
        .tools = {ToolDef{
                      .name = "read", .description = "Read a file", .schema = {{"type", "object"}}},
                  ToolDef{.name = "bash", .description = "Run", .schema = {{"type", "object"}}}},
        .max_tokens = 32000,
        .reasoning = Reasoning::high};
}

boost::json::value body_of(const lol::net::Request& r) {
    return boost::json::parse(r.body);
}

std::vector<std::string> replay(std::string_view name) {
    return lol::provider::testing::decode_fixture(Dialect::anthropic, name);
}

} // namespace

TEST_CASE("anthropic decoder: malformed and error events become ProviderError",
          "[provider][anthropic]") {
    auto decoder = make_decoder(Dialect::anthropic);
    RecordingSink sink;
    decoder->on_event("content_block_delta", "{not json", sink);
    decoder->on_event(
        "error", R"({"type":"error","error":{"type":"overloaded_error","message":"x"}})", sink);
    decoder->on_event(
        "error", R"({"type":"error","error":{"type":"rate_limit_error","message":"x"}})", sink);
    CHECK(sink.lines == std::vector<std::string>{"error:0", "error:529", "error:429"});
}

TEST_CASE("anthropic encoder golden request", "[provider][anthropic]") {
    const auto r = encode_anthropic(anthropic_endpoint(), conversation());
    CHECK(r.method == lol::net::Method::post);
    CHECK(r.url == "https://api.anthropic.com/v1/messages");
    REQUIRE(lol::net::find_header(r.headers, "x-api-key") == "test-key");
    CHECK(lol::net::find_header(r.headers, "anthropic-version") == "2023-06-01");
    CHECK(lol::net::find_header(r.headers, "content-type") == "application/json");

    const auto want = boost::json::parse(R"({
      "model": "claude-test", "max_tokens": 32000, "stream": true,
      "system": [{"type": "text", "text": "You are lol.", "cache_control": {"type": "ephemeral"}}],
      "messages": [
        {"role": "user", "content": [{"type": "text", "text": "read main",
                                      "cache_control": {"type": "ephemeral"}}]},
        {"role": "assistant", "content": [
          {"type": "thinking", "thinking": "look first", "signature": "sig-a"},
          {"type": "tool_use", "id": "toolu_1", "name": "read", "input": {"path": "main.cpp"}}]},
        {"role": "user", "content": [
          {"type": "tool_result", "tool_use_id": "toolu_1", "is_error": false, "content": [
            {"type": "text", "text": "int main() {}"},
            {"type": "image", "source": {"type": "base64", "media_type": "image/png", "data": "AAA"}}]},
          {"type": "text", "text": "thanks", "cache_control": {"type": "ephemeral"}}]}
      ],
      "tools": [
        {"name": "read", "description": "Read a file", "input_schema": {"type": "object"}},
        {"name": "bash", "description": "Run", "input_schema": {"type": "object"},
         "cache_control": {"type": "ephemeral"}}],
      "thinking": {"type": "adaptive"},
      "output_config": {"effort": "high"}
    })");
    const auto body = body_of(r);
    INFO(boost::json::serialize(body));
    CHECK(body == want); // object equality ignores key order
}

TEST_CASE("anthropic encoder drops another provider's thinking", "[provider][anthropic]") {
    auto req = conversation();
    req.messages.edit(1).provider = "openrouter";
    req.messages.push_back(Message{.role = Role::assistant,
                                   .parts = {Thinking{.text = "only thought", .signature = "s"}},
                                   .provider = "zai"});
    const auto body = body_of(encode_anthropic(anthropic_endpoint(), req));
    const auto& messages = body.at("messages").as_array();
    REQUIRE(messages.size() == 3); // the thinking-only turn from zai vanished entirely
    const auto& assistant = messages[1].at("content").as_array();
    REQUIRE(assistant.size() == 1);
    CHECK(assistant[0].at("type") == "tool_use");
}

namespace {

// A turn of `model` that calls `read` once per id, and its results: `<turn>.<call>`.
void add_turn(Request& req, std::string_view model, const std::vector<std::string>& ids) {
    Message calls{.role = Role::assistant, .model = std::string{model}, .provider = "anthropic"};
    Message results{.role = Role::tool};
    for (const auto& id : ids) {
        calls.parts.emplace_back(ToolCall{.id = id, .name = "read"});
        results.parts.emplace_back(
            ToolResult{.call_id = id,
                       .content = std::format("{}.{}", req.messages.size(), results.parts.size())});
    }
    req.messages.push_back(std::move(calls));
    req.messages.push_back(std::move(results));
}

// The ids of the calls as they are sent; each result has to have that of its own call.
std::vector<std::string> sent_ids(const Request& req) {
    std::vector<std::string> out;
    const auto body = body_of(encode_anthropic(anthropic_endpoint(), req));
    const auto& messages = body.at("messages").as_array();
    for (std::size_t i = 1; i + 1 < messages.size(); i += 2) {
        const auto& calls = messages[i].at("content").as_array();
        const auto& results = messages[i + 1].at("content").as_array();
        REQUIRE(calls.size() == results.size());
        for (std::size_t k = 0; k < calls.size(); ++k) {
            out.emplace_back(calls[k].at("id").as_string());
            CHECK(results[k].at("tool_use_id") == calls[k].at("id"));
            CHECK(results[k].at("content").as_string().ends_with(std::format(".{}", k)));
        }
    }
    return out;
}

} // namespace

TEST_CASE("anthropic encoder: Claude gets the call ids of another model as it takes them",
          "[provider][anthropic]") {
    // Failure first: after a switch from Kimi, or from a server that numbers each reply's calls
    // from 0, "String should match pattern" or "`tool_use` ids must be unique" for ever.
    Request req{.model = "claude-opus-4-6",
                .messages = {Message{.role = Role::user, .parts = {Text{"go"}}}},
                .cache = false};
    std::string before;
    const std::vector<std::vector<std::string>> turns{{"functions.glob:0", "functions.read:1"},
                                                      {"call_0"},
                                                      {"call_0", "call_0"},
                                                      {"functions_glob_0"},
                                                      {""},
                                                      {"toolu_01A"}};
    for (const auto& ids : turns) {
        add_turn(req, "another", ids);
        const auto body = encode_anthropic(anthropic_endpoint(), req).body;
        const auto refusal = strict::check(strict::Wire::anthropic, body);
        INFO(refusal.value_or(strict::Refusal{}).body);
        CHECK_FALSE(refusal.has_value());
        // The next request repeats this one to the byte, or its cache is written anew.
        CHECK(body.starts_with(before));
        REQUIRE(body.ends_with("]}"));
        before = body.substr(0, body.size() - 2);
    }
    CHECK(sent_ids(req) == std::vector<std::string>{"functions_glob_0",
                                                    "functions_read_1",
                                                    "call_0",
                                                    "call_0_2",
                                                    "call_0_3",
                                                    "functions_glob_0_2",
                                                    "call",
                                                    "toolu_01A"});
}

TEST_CASE("anthropic encoder: a model that is no Claude gets its own call ids back",
          "[provider][anthropic]") {
    // Kimi counts on from them, and stops calling tools once they were renamed.
    const std::vector<std::string> ids{"functions.glob:0", "functions.read:0"};
    Request req{.model = "kimi-k3",
                .messages = {Message{.role = Role::user, .parts = {Text{"go"}}}}};
    add_turn(req, "kimi-k3", ids);
    CHECK(sent_ids(req) == ids);
    add_turn(req, "another", {"functions.glob:0"});
    CHECK(sent_ids(req).back() == "functions_glob_0");
    // Behind a gateway's alias it may be Claude that reads them.
    req.model = "fast";
    req.stands_for = "claude-opus-4-6";
    auto endpoint = anthropic_endpoint();
    endpoint.stands_for = req.stands_for;
    const auto body = body_of(encode_anthropic(endpoint, req));
    CHECK(body.at("messages").at(1).at("content").at(0).at("id") == "functions_glob_0");
}

TEST_CASE("anthropic decoder: blocks of one reply that share an id, or have none, are two calls",
          "[provider][anthropic]") {
    for (const std::string_view id : {"call_0", ""}) {
        CAPTURE(id);
        auto decoder = make_decoder(Dialect::anthropic);
        Assembler assembler;
        for (const int index : {0, 1}) {
            decoder->on_event(
                "content_block_start",
                std::format(
                    R"({{"type":"content_block_start","index":{},"content_block":{{"type":"tool_use","id":"{}","name":"read","input":{{}}}}}})",
                    index,
                    id),
                assembler);
            decoder->on_event(
                "content_block_delta",
                std::format(
                    R"({{"type":"content_block_delta","index":{0},"delta":{{"type":"input_json_delta","partial_json":"{{\"n\":{0}}}"}}}})",
                    index),
                assembler);
        }
        const auto message = assembler.take();
        REQUIRE(message.parts.size() == 2);
        const auto& first = std::get<ToolCall>(message.parts[0]);
        const auto& second = std::get<ToolCall>(message.parts[1]);
        CHECK(first.id != second.id);
        CHECK(first.args == boost::json::parse(R"({"n":0})"));
        CHECK(second.args == boost::json::parse(R"({"n":1})"));
    }
}

TEST_CASE("anthropic encoder: redacted thinking replays as redacted_thinking",
          "[provider][anthropic]") {
    Request req{
        .model = "claude-test",
        .messages = {Message{.role = Role::assistant,
                             .parts = {Thinking{.signature = "blob", .redacted = true}, Text{"ok"}},
                             .provider = "anthropic"}}};
    const auto body = body_of(encode_anthropic(anthropic_endpoint(), req));
    const auto& content = body.at("messages").as_array()[0].at("content").as_array();
    CHECK(content[0] == boost::json::parse(R"({"type":"redacted_thinking","data":"blob"})"));
}

TEST_CASE("anthropic encoder: small max_tokens or reasoning off sends no thinking budget",
          "[provider][anthropic]") {
    auto req = conversation();
    req.model = "claude-sonnet-4-5"; // a budget model (provider_thinking_test.cpp: the forms)
    req.max_tokens = 1500;
    CHECK_FALSE(
        body_of(encode_anthropic(anthropic_endpoint(), req)).as_object().contains("thinking"));
    req.max_tokens = 4096;
    req.reasoning = Reasoning::off;
    CHECK_FALSE(
        body_of(encode_anthropic(anthropic_endpoint(), req)).as_object().contains("thinking"));
    req.reasoning = Reasoning::medium;
    CHECK(body_of(encode_anthropic(anthropic_endpoint(), req)).at("thinking").at("budget_tokens") ==
          3072);
}

TEST_CASE("anthropic encoder: a router base without /v1 and no system", "[provider][anthropic]") {
    auto ep = anthropic_endpoint();
    ep.base_url = "https://api.z.ai/api/anthropic";
    const auto r =
        encode_anthropic(ep, Request{.model = "glm", .messages = {Message{.parts = {Text{"hi"}}}}});
    CHECK(r.url == "https://api.z.ai/api/anthropic/v1/messages");
    const auto body = body_of(r).as_object();
    CHECK_FALSE(body.contains("system"));
    CHECK_FALSE(body.contains("tools"));
}

TEST_CASE("anthropic decoder replays recorded streams", "[provider][anthropic]") {
    CHECK(replay("anthropic/text.sse") == std::vector<std::string>{"usage:12/1/100/0",
                                                                   "text:",
                                                                   "text:Hello",
                                                                   "text: from",
                                                                   "text: lol.",
                                                                   "usage:0/5/0/0",
                                                                   "stop:end_turn"});
    CHECK(replay("anthropic/tool_call.sse") ==
          std::vector<std::string>{"usage:20/1/0/0",
                                   "text:",
                                   "text:Reading it.",
                                   "tool_start:toolu_01A:read",
                                   "tool_args:toolu_01A:",
                                   R"(tool_args:toolu_01A:{"path": "src/)",
                                   R"(tool_args:toolu_01A:main.cpp"})",
                                   "tool_end:toolu_01A",
                                   "usage:0/15/0/0",
                                   "stop:tool_use"});
    const auto thinking = replay("anthropic/thinking.sse");
    CHECK(thinking[1] == "thinking::");
    CHECK(thinking[2] == "thinking:Plan: :");
    CHECK(thinking[4] == "thinking::EqQBCgIYAhIM1gbcDa9GJwZA2b3h");
    const auto error = replay("anthropic/error.sse");
    CHECK(error.back() == "error:529");
}

TEST_CASE("anthropic decoder: a body cut after message_delta claims no stop",
          "[provider][anthropic]") {
    auto decoder = make_decoder(Dialect::anthropic);
    RecordingSink sink;
    decoder->on_event(
        "message_delta",
        R"({"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":5}})",
        sink);
    decoder->finish(sink);
    CHECK(std::ranges::none_of(sink.lines,
                               [](const std::string& l) { return l.starts_with("stop:"); }));
    decoder->on_event("message_stop", R"({"type":"message_stop"})", sink);
    CHECK(sink.lines.back() == "stop:end_turn");
}

TEST_CASE("a model lol picked goes only to hosts that keep nothing, where the gateway can ask",
          "[provider][anthropic][chat][staff]") {
    auto request = conversation();
    auto endpoint = anthropic_endpoint();
    const auto policy = [&](Dialect dialect) {
        endpoint.dialect = dialect;
        const auto sent = body_of(encode(endpoint, request));
        const auto* provider = sent.as_object().if_contains("provider");
        return provider != nullptr ? boost::json::serialize(*provider) : std::string{};
    };
    for (const auto dialect :
         {Dialect::anthropic, Dialect::openai_chat, Dialect::openai_responses}) {
        request.deny_data_collection = true;
        endpoint.base_url = "https://llm.example.test"; // it may refuse a field it does not know
        CHECK(policy(dialect).empty());
        for (const auto* base :
             {"https://openrouter.ai/api/v1", "https://eu.openrouter.ai/api/v1"}) {
            endpoint.base_url = base;
            CHECK(policy(dialect) == R"({"data_collection":"deny"})");
        }
        request.deny_data_collection = false; // a model the user named: their terms, their choice
        CHECK(policy(dialect).empty());
    }
}

TEST_CASE("OpenRouter gets require_parameters in every format, other hosts never",
          "[provider][anthropic][chat][responses]") {
    const auto request = conversation();
    for (const auto dialect :
         {Dialect::anthropic, Dialect::openai_chat, Dialect::openai_responses}) {
        CAPTURE(to_string(dialect));
        for (const auto* base : {"https://openrouter.ai/api/v1",
                                 "https://api.anthropic.com",
                                 "https://api.openai.com/v1",
                                 "https://llm.example.test"}) {
            CAPTURE(base);
            const Endpoint endpoint{.name = "p",
                                    .base_url = base,
                                    .key = "k",
                                    .dialect = dialect,
                                    .quirks = quirks_for_host(host_of(base))};
            const auto sent = body_of(encode(endpoint, request));
            const auto* provider = sent.as_object().if_contains("provider");
            if (host_of(base) == "openrouter.ai") {
                REQUIRE(provider != nullptr);
                CHECK(boost::json::serialize(*provider) == R"({"require_parameters":true})");
            } else {
                CHECK(provider == nullptr);
            }
        }
    }
}

TEST_CASE("OpenRouter is told which host to prefer, unless the model's id says it",
          "[provider][anthropic][chat][responses]") {
    auto request = conversation();
    for (const auto dialect :
         {Dialect::anthropic, Dialect::openai_chat, Dialect::openai_responses}) {
        CAPTURE(to_string(dialect));
        Endpoint endpoint{.name = "p",
                          .base_url = "https://openrouter.ai/api/v1",
                          .key = "k",
                          .dialect = dialect,
                          .quirks = quirks_for_host("openrouter.ai"),
                          .openrouter_routing = {{"sort", "price"}}};
        const auto sent = [&](std::string model) {
            request.model = std::move(model);
            const auto body = body_of(encode(endpoint, request));
            CHECK(body.as_object().at("model").as_string() == request.model); // as it was named
            const auto* provider = body.as_object().if_contains("provider");
            return provider == nullptr ? std::string{} : boost::json::serialize(*provider);
        };
        CHECK(sent("z-ai/glm-5.4") == R"({"sort":"price","require_parameters":true})");
        CHECK(sent("z-ai/glm-5.4:free") == R"({"sort":"price","require_parameters":true})");
        CHECK(sent("z-ai/glm-5.4:online") == R"({"sort":"price","require_parameters":true})");
        for (const auto* ending : {":nitro", ":floor", ":exacto", ":free:nitro"}) {
            CHECK(sent(std::string{"z-ai/glm-5.4"} + ending) == R"({"require_parameters":true})");
        }
        endpoint.quirks.require_parameters = false;
        CHECK(sent("z-ai/glm-5.4:nitro").empty()); // no empty object
    }
}

TEST_CASE("anthropic encoder: a token goes as Bearer, an API key as x-api-key",
          "[provider][anthropic]") {
    auto endpoint = anthropic_endpoint();
    auto r = encode_anthropic(endpoint, conversation());
    CHECK(lol::net::find_header(r.headers, "x-api-key") == "test-key");
    CHECK_FALSE(lol::net::find_header(r.headers, "authorization"));

    endpoint.bearer = true;
    r = encode_anthropic(endpoint, conversation());
    CHECK(lol::net::find_header(r.headers, "authorization") == "Bearer test-key");
    CHECK_FALSE(lol::net::find_header(r.headers, "x-api-key"));
    CHECK(lol::net::find_header(r.headers, "anthropic-version") == "2023-06-01");
}

TEST_CASE("anthropic: a refusal that names a picture's place gives its ordinal in the request",
          "[provider][anthropic]") {
    const auto shot = [](std::string id, std::string data) {
        return Message{.role = Role::tool,
                       .parts = {ToolResult{.call_id = std::move(id), .content = "read"},
                                 Image{.media_type = "image/png", .base64 = std::move(data)}}};
    };
    const auto read = [](std::string id) {
        return Message{.role = Role::assistant,
                       .parts = {ToolCall{.id = std::move(id), .name = "read", .args = {}}}};
    };
    const Request request{.model = "claude-test",
                          .messages = {Message{.role = Role::user, .parts = {Text{"look"}}},
                                       read("t1"),
                                       shot("t1", "QUFB"),
                                       read("t2"),
                                       shot("t2", "QkJC")}};
    const auto sent = encode_anthropic(anthropic_endpoint(), request).body;
    const auto at = [&](std::string_view body) { return named_image(body, sent); };
    // Wire turns: 0 user, 1 assistant, 2 user (first picture, in its tool result), 3, 4 user.
    CHECK(at(R"({"error":{"message":"messages.2.content.0.content.1: image exceeds 5 MB"}})") == 0);
    CHECK(at(R"({"error":{"param":"messages.[4].content.[0].content.[1]","message":"bad"}})") == 1);
    // A place that is no picture (a message, a tool result) names none: never a guess.
    CHECK_FALSE(at(R"({"error":{"message":"messages.4.content.0: image exceeds 5 MB"}})"));
    CHECK_FALSE(at(R"({"error":{"message":"messages.4: image exceeds 5 MB"}})"));
    CHECK_FALSE(at(R"({"error":{"message":"messages.0.content.0: image is bad"}})"));
    CHECK_FALSE(at(R"({"error":{"message":"messages.9.content.0: image is bad"}})"));
    CHECK_FALSE(at(R"({"error":{"message":"image exceeds 5 MB"}})"));
    CHECK_FALSE(named_image("messages.2", "not json"));
}

TEST_CASE("anthropic: a picture's ordinal counts only pictures sent, down the whole place",
          "[provider][anthropic]") {
    // Failure first: a call's input holding {"type":"image"} counted as a picture, and a place
    // inside a tool result's content gave its first picture, not the one named.
    const Request request{
        .model = "claude-test",
        .messages = {
            Message{.role = Role::user, .parts = {Text{"draw"}}},
            Message{.role = Role::assistant,
                    .parts = {ToolCall{
                        .id = "t1", .name = "render", .args = {{"block", {{"type", "image"}}}}}}},
            Message{.role = Role::tool,
                    .parts = {ToolResult{.call_id = "t1", .content = "two shots"},
                              Image{.media_type = "image/png", .base64 = "QUFB"},
                              Image{.media_type = "image/png", .base64 = "QkJC"}}}}};
    const auto sent = encode_anthropic(anthropic_endpoint(), request).body;
    // Wire: 0 user, 1 assistant (tool_use), 2 user [tool_result{content: [text, image, image]}].
    CHECK(named_image("messages.2.content.0.content.1: image exceeds 5 MB", sent) == 0);
    CHECK(named_image("messages.2.content.0.content.2: image exceeds 5 MB", sent) == 1);
    CHECK(named_image("messages.2.content.0.content.2.source.data: image exceeds 5 MB", sent) == 1);
    CHECK_FALSE(named_image("messages.1.content.0.input.block: image is bad", sent));
    CHECK_FALSE(named_image("messages.2.content.0.content.99: image exceeds 5 MB", sent));
}
