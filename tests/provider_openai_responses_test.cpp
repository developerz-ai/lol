#include "lol/provider/dialect.hpp"

#include "support/provider_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace lol::provider;
using lol::provider::testing::decode_fixture;
using lol::provider::testing::must;
using lol::provider::testing::RecordingSink;

namespace {

Endpoint openai_endpoint() {
    return Endpoint{.name = "openai",
                    .base_url = "https://api.openai.com/v1",
                    .key = "test-key",
                    .dialect = Dialect::openai_responses,
                    .quirks = quirks_for_host("api.openai.com")};
}

} // namespace

TEST_CASE("responses decoder: malformed, failed and error events become ProviderError",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event("x", "not json", sink);
    decoder->on_event(
        "error", R"({"type":"error","code":"rate_limit_exceeded","message":"x"})", sink);
    decoder->on_event("response.completed", R"({"type":"response.completed"})", sink);
    CHECK(sink.lines == std::vector<std::string>{"error:0", "error:429", "error:0"});

    CHECK(decode_fixture(Dialect::openai_responses, "openai/error.sse").back() == "error:500");
}

TEST_CASE("responses encoder golden request", "[provider][responses]") {
    Request req{
        .model = "gpt-test",
        .system = "You are lol.",
        .system_tail = "Today is Monday.",
        .messages =
            {Message{.role = Role::user,
                     .parts = {Text{"look"}, Image{.media_type = "image/png", .base64 = "AAA"}}},
             Message{.role = Role::assistant,
                     .parts = {Thinking{.text = "a summary, unsealed: never replayed"},
                               Text{"Reading."},
                               ToolCall{.id = "call_1", .name = "read", .args = {{"path", "a"}}}},
                     .provider = "openai"},
             Message{.role = Role::tool,
                     .parts = {ToolResult{.call_id = "call_1", .content = "data"}}},
             Message{.role = Role::system, .parts = {Text{"context at 75 %"}}}},
        .tools = {ToolDef{
            .name = "read", .description = "Read a file", .schema = {{"type", "object"}}}},
        .max_tokens = 4000,
        .reasoning = Reasoning::medium,
        .agent = "main",
        .session_secret = "s3cret"};
    const auto r = encode_openai_responses(openai_endpoint(), req);
    CHECK(r.url == "https://api.openai.com/v1/responses");
    CHECK(lol::net::find_header(r.headers, "authorization") == "Bearer test-key");
    const auto want = boost::json::parse(R"({
      "model": "gpt-test", "stream": true, "store": false, "max_output_tokens": 4000,
      "input": [
        {"role": "developer", "content": [{"type": "input_text", "text": "You are lol."}]},
        {"role": "developer", "content": [{"type": "input_text", "text": "Today is Monday."}]},
        {"role": "user", "content": [{"type": "input_text", "text": "look"},
                                     {"type": "input_image", "image_url": "data:image/png;base64,AAA"}]},
        {"role": "assistant", "content": "Reading."},
        {"type": "function_call", "call_id": "call_1", "name": "read", "arguments": "{\"path\":\"a\"}"},
        {"type": "function_call_output", "call_id": "call_1", "output": "data"},
        {"role": "developer", "content": [{"type": "input_text", "text": "context at 75 %"}]}
      ],
      "tools": [{"type": "function", "name": "read", "description": "Read a file",
                 "parameters": {"type": "object"}, "strict": false}],
      "reasoning": {"effort": "medium", "summary": "auto"},
      "prompt_cache_key": "5d87f453769cd530caf0f856cae3c5ce:main"
    })");
    const auto body = boost::json::parse(r.body);
    INFO(boost::json::serialize(body));
    CHECK(body == want);
}

TEST_CASE("responses: a reasoning item goes back sealed, before the call it led to",
          "[provider][responses]") {
    // Failure first: it was dropped, so each step of a tool loop thought from nothing.
    auto decoder = make_decoder(Dialect::openai_responses);
    Assembler assembler;
    lol::net::SseParser parser;
    const auto recorded = lol::provider::testing::fixture("openai/reasoning_tool_call.sse");
    parser.feed(std::string_view{recorded.body});
    for (auto next = parser.next(); next && next->has_value(); next = parser.next()) {
        const auto& event = must(*next);
        decoder->on_event(event.event, event.data, assembler);
    }
    auto reply = assembler.take();
    reply.provider = "openai";
    CHECK(reply.usage == Usage{.in = 100, .out = 60, .cache_read = 4000, .cache_write = 900});
    REQUIRE(reply.parts.size() == 2);
    CHECK(std::get<Thinking>(reply.parts[0]).text == "Read it.");

    Request req{
        .model = "gpt-test",
        .messages = {Message{.role = Role::user, .parts = {Text{"read a"}}},
                     reply,
                     Message{.role = Role::tool,
                             .parts = {ToolResult{.call_id = "call_oa_1", .content = "data"}}}},
        .max_tokens = 10};
    const auto input = [&](const Request& r) {
        return boost::json::parse(encode_openai_responses(openai_endpoint(), r).body).at("input");
    };
    CHECK(input(req) == boost::json::parse(R"([
      {"role": "user", "content": [{"type": "input_text", "text": "read a"}]},
      {"type": "reasoning", "id": "rs_1", "encrypted_content": "gAAAABrs1",
       "summary": [{"type": "summary_text", "text": "Read it."}]},
      {"type": "function_call", "call_id": "call_oa_1", "name": "read",
       "arguments": "{\"path\":\"a\"}"},
      {"type": "function_call_output", "call_id": "call_oa_1", "output": "data"}
    ])"));

    // Another provider's, and one with nothing after it (a 400 there), stay out.
    req.messages.edit(1).provider = "mar";
    CHECK(input(req).as_array().size() == 3);
    req.messages.edit(1).provider = "openai";
    req.messages.edit(1).parts.pop_back();
    req.messages.pop_back();
    CHECK(input(req).as_array().size() == 1);
}

TEST_CASE("responses decoder replays recorded streams", "[provider][responses]") {
    CHECK(decode_fixture(Dialect::openai_responses, "openai/tool_call.sse") ==
          std::vector<std::string>{"text:Reading it.",
                                   "tool_start:call_oa_1:read",
                                   R"(tool_args:call_oa_1:{"path": "src/)",
                                   R"(tool_args:call_oa_1:main.cpp"})",
                                   "tool_end:call_oa_1",
                                   "usage:20/15/0/0",
                                   "stop:tool_use"});
    CHECK(decode_fixture(Dialect::openai_responses, "openai/incomplete.sse").back() ==
          "stop:max_tokens");
}

TEST_CASE("responses decoder: arguments only in .done still arrive", "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":"{\"pattern\":\"*\"}"})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{
                            "tool_start:c:glob", R"(tool_args:c:{"pattern":"*"})", "tool_end:c"});
}

TEST_CASE("responses decoder: an empty delta does not hide the final arguments",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "", R"({"type":"response.function_call_arguments.delta","item_id":"fc","delta":""})", sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":"{\"pattern\":\"*\"}"})",
        sink);
    CHECK(std::ranges::find(sink.lines, R"(tool_args:c:{"pattern":"*"})") != sink.lines.end());
}

TEST_CASE("responses decoder: arguments only in the finished item still arrive",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.output_item.done","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob","arguments":"{\"pattern\":\"*\"}"}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{
                            "tool_start:c:glob", R"(tool_args:c:{"pattern":"*"})", "tool_end:c"});
}

TEST_CASE("responses decoder: hostile token counts never go negative", "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.completed","response":{"usage":{"input_tokens":9223372036854775807,"output_tokens":-5,"input_tokens_details":{"cached_tokens":-1}}}})",
        sink);
    CHECK(sink.lines ==
          std::vector<std::string>{"usage:9223372036854775807/0/0/0", "stop:end_turn"});
}

TEST_CASE("responses decoder: an empty arguments-done waits for the finished item",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":""})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.output_item.done","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob","arguments":"{\"pattern\":\"*\"}"}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{
                            "tool_start:c:glob", R"(tool_args:c:{"pattern":"*"})", "tool_end:c"});
}

TEST_CASE("responses decoder: the final arguments complete a partial delta",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.delta","item_id":"fc","delta":"{"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":"{\"pattern\":\"*\"}"})",
        sink);
    CHECK(sink.lines ==
          std::vector<std::string>{
              "tool_start:c:glob", "tool_args:c:{", R"(tool_args:c:"pattern":"*"})", "tool_end:c"});
}

TEST_CASE("responses decoder: a partial delta and an empty done wait for the finished item",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.delta","item_id":"fc","delta":"{"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":""})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.output_item.done","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob","arguments":"{\"pattern\":\"*\"}"}})",
        sink);
    CHECK(sink.lines ==
          std::vector<std::string>{
              "tool_start:c:glob", "tool_args:c:{", R"(tool_args:c:"pattern":"*"})", "tool_end:c"});
}

TEST_CASE("responses decoder: final arguments that contradict the deltas fail the turn",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"read"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.delta","item_id":"fc","delta":"{}"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":"{\"path\":\"a\"}"})",
        sink);
    CHECK(std::ranges::find(sink.lines, "error:0") != sink.lines.end());
}

TEST_CASE("responses decoder: a finished item contradicting closed arguments fails the turn",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"read"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.delta","item_id":"fc","delta":"{}"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":"{}"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.output_item.done","item":{"type":"function_call","id":"fc","call_id":"c","name":"read","arguments":"{\"path\":\"a\"}"}})",
        sink);
    CHECK(std::ranges::find(sink.lines, "error:0") != sink.lines.end());
}

TEST_CASE("responses decoder: the same arguments written differently are no contradiction",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"read"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":"{\"path\":\"a\"}"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.output_item.done","item":{"type":"function_call","id":"fc","call_id":"c","name":"read","arguments":"{ \"path\": \"a\" }"}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{
                            "tool_start:c:read", R"(tool_args:c:{"path":"a"})", "tool_end:c"});
}

TEST_CASE("responses encoder: system turns use the system role when developer is refused",
          "[provider][responses]") {
    auto ep = openai_endpoint();
    ep.quirks.developer_role = false;
    const Request req{.model = "gpt-test",
                      .messages = {Message{.role = Role::system, .parts = {Text{"note"}}}},
                      .max_tokens = 10};
    const auto body = boost::json::parse(encode_openai_responses(ep, req).body);
    CHECK(body.at("input").at(0).at("role") == "system");
}

TEST_CASE("responses decoder: open calls take their arguments from the terminal output",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.delta","item_id":"fc","delta":"{"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.completed","response":{"output":[{"type":"function_call","id":"fc","call_id":"c","name":"glob","arguments":"{\"pattern\":\"*\"}"}]}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{"tool_start:c:glob",
                                                 "tool_args:c:{",
                                                 R"(tool_args:c:"pattern":"*"})",
                                                 "tool_end:c",
                                                 "stop:tool_use"});
}

TEST_CASE("responses decoder: an empty finished item leaves the call to the terminal output",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.delta","item_id":"fc","delta":"{"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.output_item.done","item":{"type":"function_call","id":"fc","call_id":"c","name":"glob","arguments":""}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.completed","response":{"output":[{"type":"function_call","id":"fc","arguments":"{\"pattern\":\"*\"}"}]}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{"tool_start:c:glob",
                                                 "tool_args:c:{",
                                                 R"(tool_args:c:"pattern":"*"})",
                                                 "tool_end:c",
                                                 "stop:tool_use"});
}

TEST_CASE("responses decoder: terminal output contradicting a closed call fails the turn",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","id":"fc","call_id":"c","name":"read"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.function_call_arguments.done","item_id":"fc","arguments":"{}"})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.completed","response":{"output":[{"type":"function_call","id":"fc","arguments":"{\"path\":\"a\"}"}]}})",
        sink);
    CHECK(std::ranges::find(sink.lines, "error:0") != sink.lines.end());
}

TEST_CASE("responses decoder: a call only in the terminal output is rebuilt",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.completed","response":{"output":[{"type":"function_call","id":"fc","call_id":"c","name":"glob","arguments":"{\"pattern\":\"*\"}"}]}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{"tool_start:c:glob",
                                                 R"(tool_args:c:{"pattern":"*"})",
                                                 "tool_end:c",
                                                 "stop:tool_use"});
}

TEST_CASE("responses decoder: terminal calls without an item id match by call_id",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event("",
                      R"({"type":"response.completed","response":{"output":[)"
                      R"({"type":"function_call","call_id":"a","name":"glob","arguments":"{}"},)"
                      R"({"type":"function_call","call_id":"b","name":"glob","arguments":"{}"},)"
                      R"({"type":"function_call","name":"glob","arguments":"{}"}]}})",
                      sink);
    CHECK(sink.lines == std::vector<std::string>{"tool_start:a:glob",
                                                 "tool_args:a:{}",
                                                 "tool_end:a",
                                                 "tool_start:b:glob",
                                                 "tool_args:b:{}",
                                                 "tool_end:b",
                                                 "error:0",
                                                 "stop:tool_use"});
}

TEST_CASE("responses decoder: a call announced by call_id is not started twice",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.output_item.added","item":{"type":"function_call","call_id":"c","name":"glob"}})",
        sink);
    decoder->on_event(
        "",
        R"({"type":"response.completed","response":{"output":[{"type":"function_call","id":"fc","call_id":"c","name":"glob","arguments":"{}"}]}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{
                            "tool_start:c:glob", "tool_args:c:{}", "tool_end:c", "stop:tool_use"});
}

TEST_CASE("responses decoder: a terminal-only call without call_id fails the turn",
          "[provider][responses]") {
    auto decoder = make_decoder(Dialect::openai_responses);
    RecordingSink sink;
    decoder->on_event(
        "",
        R"({"type":"response.completed","response":{"output":[{"type":"function_call","id":"fc","name":"glob","arguments":"{}"}]}})",
        sink);
    CHECK(sink.lines == std::vector<std::string>{"error:0", "stop:end_turn"});
}
