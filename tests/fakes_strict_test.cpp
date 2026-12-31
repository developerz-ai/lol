// The strict checker every fake provider runs (tests/support/strict_wire.hpp): each rule refuses
// with the vendor's body first, then a body the vendor takes passes.

#include "support/strict_wire.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>

namespace strict = lol::test::strict;
using strict::Wire;

namespace {

std::string message_of(const std::optional<strict::Refusal>& r) {
    REQUIRE(r.has_value());
    const auto refusal = r.value_or(strict::Refusal{});
    CHECK(refusal.status == 400);
    const auto body = boost::json::parse(refusal.body).as_object();
    if (const auto* e = body.if_contains("error"); e != nullptr && e->is_object()) {
        return std::string{e->as_object().at("message").as_string()};
    }
    FAIL("no error object in " << refusal.body);
    return {};
}

std::string
anthropic(std::string_view model, std::string_view messages, std::string_view extra = {}) {
    return std::format(R"({{"model":"{}","max_tokens":16384,"stream":true{},"messages":{}}})",
                       model,
                       extra,
                       messages);
}

constexpr std::string_view kHello = R"([{"role":"user","content":[{"type":"text","text":"hi"}]}])";

} // namespace

TEST_CASE("strict: invalid UTF-8 is refused in every dialect", "[fakes]") {
    const std::string bad = anthropic("claude-opus-4-5",
                                      R"([{"role":"user","content":[{"type":"text","text":"caf)"
                                      "\xe9"
                                      R"("}]}])");
    CHECK(message_of(strict::check(Wire::anthropic, bad))
              .starts_with("The request body is not valid JSON"));
    const auto chat = strict::check(Wire::openai_chat, bad);
    CHECK(message_of(chat).starts_with("We could not parse the JSON body"));
    CHECK(chat.value_or(strict::Refusal{}).body.contains(R"("type":"invalid_request_error")"));
    // Overlong and surrogate forms are not UTF-8 either.
    CHECK(strict::check(Wire::openai_chat, "{\"a\":\"\xc0\xaf\"}"));
    CHECK(strict::check(Wire::openai_chat, "{\"a\":\"\xed\xa0\x80\"}"));
    CHECK_FALSE(strict::check(
        Wire::anthropic, anthropic("glm-4.6", R"([{"role":"user","content":"caf\u00e9 €"}])")));
}

TEST_CASE("strict: thinking form per model", "[fakes]") {
    constexpr std::string_view kEnabled = R"(,"thinking":{"type":"enabled","budget_tokens":8192})";
    constexpr std::string_view kAdaptive = R"(,"thinking":{"type":"adaptive"})";
    constexpr std::string_view kDisabled = R"(,"thinking":{"type":"disabled"})";
    const auto enabled_refused =
        R"("thinking.type.enabled" is not supported for this model. Use "thinking.type.adaptive" and "output_config.effort" to control thinking behavior.)";
    CHECK(message_of(strict::check(
              Wire::anthropic, anthropic("claude-opus-4-7", kHello, kEnabled))) == enabled_refused);
    CHECK(message_of(
              strict::check(Wire::anthropic, anthropic("claude-fable-5-2", kHello, kEnabled))) ==
          enabled_refused);
    CHECK(message_of(strict::check(Wire::anthropic,
                                   anthropic("anthropic/claude-sonnet-5.5", kHello, kEnabled))) ==
          enabled_refused);
    // A name without a version: Mythos is adaptive-only all the same.
    CHECK(message_of(strict::check(Wire::anthropic,
                                   anthropic("claude-mythos-preview", kHello, kEnabled))) ==
          enabled_refused);
    CHECK(message_of(
              strict::check(Wire::anthropic, anthropic("claude-mythos-preview", kHello, kDisabled)))
              .starts_with(R"("thinking.type.disabled" is not supported)"));
    CHECK(message_of(strict::check(Wire::anthropic,
                                   anthropic("claude-haiku-4-5-20251001", kHello, kAdaptive))) ==
          "adaptive thinking is not supported on this model");
    CHECK(
        message_of(strict::check(Wire::anthropic, anthropic("claude-opus-5-5", kHello, kDisabled)))
            .starts_with(R"("thinking.type.disabled" is not supported)"));
    CHECK(strict::check(Wire::anthropic,
                        anthropic("claude-sonnet-4-5",
                                  kHello,
                                  R"(,"thinking":{"type":"enabled","budget_tokens":512})")));
    CHECK(
        message_of(
            strict::check(
                Wire::anthropic,
                R"({"model":"claude-sonnet-4-5","max_tokens":4096,"thinking":{"type":"enabled","budget_tokens":8192},"messages":[{"role":"user","content":"hi"}]})"))
            .starts_with("`max_tokens` must be greater than `thinking.budget_tokens`"));

    // Taken: each model's own form, both on 4.6, and any form on a model that is not Claude.
    CHECK_FALSE(strict::check(Wire::anthropic, anthropic("claude-opus-4-7", kHello, kAdaptive)));
    CHECK_FALSE(strict::check(Wire::anthropic, anthropic("claude-sonnet-4-5", kHello, kEnabled)));
    CHECK_FALSE(strict::check(Wire::anthropic, anthropic("claude-sonnet-4-6", kHello, kEnabled)));
    CHECK_FALSE(strict::check(Wire::anthropic, anthropic("claude-sonnet-4-6", kHello, kAdaptive)));
    CHECK_FALSE(strict::check(Wire::anthropic, anthropic("glm-4.6", kHello, kEnabled)));
    CHECK_FALSE(strict::check(Wire::anthropic, anthropic("claude-opus-5-5", kHello)));
}

TEST_CASE("strict: a thinking block is bound to what came before it", "[fakes]") {
    const std::string first =
        anthropic("claude-opus-5-5", kHello, R"(,"system":[{"type":"text","text":"sys"}])");
    const boost::json::array before{};
    const auto sig = strict::sign_thinking(first, before, "plan");
    const auto turn2 = [&](std::string_view system,
                           std::string_view thinking,
                           std::string_view user) {
        return std::format(
            R"({{"model":"claude-opus-5-5","max_tokens":16384,"system":[{{"type":"text","text":"{}","cache_control":{{"type":"ephemeral"}}}}],"messages":[{}{{"role":"assistant","content":[{{"type":"thinking","thinking":"{}","signature":"{}"}},{{"type":"tool_use","id":"t1","name":"bash","input":{{}}}}]}},{{"role":"user","content":[{{"type":"tool_result","tool_use_id":"t1","content":"ok"}}]}}]}})",
            system,
            user,
            thinking,
            sig);
    };
    const std::string user = R"({"role":"user","content":[{"type":"text","text":"hi"}]},)";

    // The system changed: bound to a different conversation.
    const auto moved = message_of(strict::check(Wire::anthropic, turn2("sys v2", "plan", user)));
    CHECK(moved.starts_with("messages.1.content.0: Invalid `signature` in `thinking` block. The "
                            "block is bound to a different conversation."));
    // An earlier message rewritten (as an elided read would be).
    const std::string edited =
        R"({"role":"user","content":[{"type":"text","text":"hi, elided"}]},)";
    CHECK(message_of(strict::check(Wire::anthropic, turn2("sys", "plan", edited)))
              .contains("bound to a different conversation"));
    // Its own text changed in the latest turn.
    CHECK(message_of(strict::check(Wire::anthropic, turn2("sys", "plan!", user)))
              .contains("cannot be modified"));
    // Unchanged, a moved cache mark included: taken.
    CHECK_FALSE(strict::check(Wire::anthropic, turn2("sys", "plan", user)));
    // A model without preserved thinking only checks the latest turn's text.
    auto old = turn2("sys v2", "plan", user);
    old.replace(old.find("claude-opus-5-5"), 15, "claude-opus-4-6");
    CHECK_FALSE(strict::check(Wire::anthropic, old));
}

TEST_CASE("strict: a bare string and its one text block are the same prefix", "[fakes]") {
    const std::string first = anthropic("claude-opus-5-5", R"([{"role":"user","content":"hi"}])");
    const auto sig = strict::sign_thinking(first, boost::json::array{}, "plan");
    const auto turn2 = std::format(
        R"([{{"role":"user","content":[{{"type":"text","text":"hi"}}]}},{{"role":"assistant","content":[{{"type":"thinking","thinking":"plan","signature":"{}"}},{{"type":"text","text":"ok"}}]}},{{"role":"user","content":"next"}}])",
        sig);
    const auto refusal = strict::check(Wire::anthropic, anthropic("claude-opus-5-5", turn2));
    CHECK_FALSE(refusal);
    INFO(refusal.value_or(strict::Refusal{}).body);
}

TEST_CASE("strict: a chain of signed turns is taken unchanged and refused edited", "[fakes]") {
    // Each turn signed behind the one before, as a long run sends them: every block is checked
    // against its own prefix in one request.
    boost::json::array messages{{{"role", "user"}, {"content", "go"}}};
    const auto body = [&] {
        return boost::json::serialize(boost::json::object{
            {"model", "claude-opus-5-5"}, {"max_tokens", 16384}, {"messages", messages}});
    };
    for (int t = 0; t < 6; ++t) {
        const auto thought = std::format("step {}", t);
        const auto sig = strict::sign_thinking(body(), boost::json::array{}, thought);
        messages.push_back({{"role", "assistant"},
                            {"content",
                             {{{"type", "thinking"}, {"thinking", thought}, {"signature", sig}},
                              {{"type", "tool_use"},
                               {"id", std::format("t{}", t)},
                               {"name", "bash"},
                               {"input", boost::json::object{}}}}}});
        messages.push_back({{"role", "user"},
                            {"content",
                             {{{"type", "tool_result"},
                               {"tool_use_id", std::format("t{}", t)},
                               {"content", "ok"}}}}});
        const auto refusal = strict::check(Wire::anthropic, body());
        INFO(refusal.value_or(strict::Refusal{}).body);
        CHECK_FALSE(refusal);
    }
    // A tool result in the middle rewritten: every later block is bound to something else.
    messages[6].as_object()["content"].as_array()[0].as_object()["content"] = "elided";
    CHECK(message_of(strict::check(Wire::anthropic, body()))
              .starts_with("messages.7.content.0: Invalid `signature` in `thinking` block."));
}

TEST_CASE("strict: content that is neither a string nor blocks is refused", "[fakes]") {
    CHECK(message_of(
              strict::check(Wire::anthropic,
                            anthropic("claude-opus-4-6", R"([{"role":"user","content":null}])"))) ==
          "messages.0.content: Input should be a valid string or a valid list");
    CHECK(message_of(strict::check(Wire::anthropic,
                                   anthropic("claude-opus-4-6", R"([{"role":"user"}])"))) ==
          "messages.0.content: Field required");
}

TEST_CASE("strict: every call is answered, and only calls are", "[fakes]") {
    const auto missing = strict::check(
        Wire::anthropic,
        anthropic(
            "claude-opus-4-6",
            R"([{"role":"user","content":"go"},{"role":"assistant","content":[{"type":"tool_use","id":"a","name":"x","input":{}},{"type":"tool_use","id":"b","name":"x","input":{}}]},{"role":"user","content":[{"type":"tool_result","tool_use_id":"a","content":"1"}]}])"));
    CHECK(message_of(missing).starts_with("messages.1: `tool_use` ids were found without "
                                          "`tool_result` blocks immediately after: b."));
    CHECK(
        message_of(
            strict::check(
                Wire::anthropic,
                anthropic(
                    "claude-opus-4-6",
                    R"([{"role":"user","content":[{"type":"tool_result","tool_use_id":"zz","content":"1"}]}])")))
            .contains("unexpected `tool_use_id` found in `tool_result` blocks: zz"));
    CHECK(
        message_of(
            strict::check(
                Wire::openai_chat,
                R"({"model":"m","messages":[{"role":"user","content":"go"},{"role":"assistant","content":null,"tool_calls":[{"id":"c1","type":"function","function":{"name":"x","arguments":"{}"}}]},{"role":"user","content":"next"}]})"))
            .ends_with("did not have response messages: c1"));
    CHECK(
        message_of(
            strict::check(
                Wire::openai_chat,
                R"({"model":"m","messages":[{"role":"tool","tool_call_id":"c9","content":"x"}]})"))
            .contains("must be a response to a preceeding message with 'tool_calls'"));
    CHECK(
        message_of(strict::check(
            Wire::openai_responses,
            R"({"model":"m","input":[{"role":"user","content":"go"},{"type":"function_call","call_id":"f1","name":"x","arguments":"{}"}]})")) ==
        "No tool output found for function call f1.");
    CHECK(
        message_of(strict::check(
            Wire::openai_responses,
            R"({"model":"m","input":[{"type":"function_call_output","call_id":"f2","output":"x"}]})")) ==
        "No tool call found for function call output with call_id f2.");

    CHECK_FALSE(strict::check(
        Wire::openai_chat,
        R"({"model":"m","messages":[{"role":"system","content":"s"},{"role":"user","content":"go"},{"role":"assistant","content":null,"tool_calls":[{"id":"c1"},{"id":"c2"}]},{"role":"tool","tool_call_id":"c2","content":"2"},{"role":"tool","tool_call_id":"c1","content":"1"}]})"));
    CHECK_FALSE(strict::check(
        Wire::openai_responses,
        R"({"model":"m","input":[{"role":"user","content":"go"},{"type":"function_call","call_id":"f1"},{"type":"function_call_output","call_id":"f1","output":"x"}]})"));
}

TEST_CASE("strict: a call another model made is taken only as this one takes it", "[fakes]") {
    const auto turns = [](std::string_view first, std::string_view second, std::string_view name) {
        const auto turn = [name](std::string_view id) {
            return std::format(
                R"({{"role":"assistant","content":[{{"type":"tool_use","id":"{0}","name":"{1}","input":{{}}}}]}},)"
                R"({{"role":"user","content":[{{"type":"tool_result","tool_use_id":"{0}","content":"1"}}]}})",
                id,
                name);
        };
        return std::format(
            R"([{{"role":"user","content":"go"}},{},{}])", turn(first), turn(second));
    };
    CHECK(message_of(strict::check(
              Wire::anthropic,
              anthropic("claude-opus-4-6", turns("functions.read:0", "b", "read")))) ==
          "messages.1.content.0.tool_use.id: String should match pattern '^[a-zA-Z0-9_-]+$'");
    CHECK(message_of(strict::check(
              Wire::anthropic, anthropic("claude-opus-4-6", turns("call_0", "call_0", "read")))) ==
          "messages.3.content.0: `tool_use` ids must be unique");
    CHECK(message_of(strict::check(
              Wire::anthropic, anthropic("claude-opus-4-6", turns("a", "b", "functions.read")))) ==
          "messages.1.content.0.tool_use.name: String should match pattern "
          "'^[a-zA-Z0-9_-]{1,128}$'");
    CHECK_FALSE(strict::check(Wire::anthropic,
                              anthropic("claude-opus-4-6", turns("call_0", "call_1", "read"))));
    // Kimi's own ids, back at Kimi.
    CHECK_FALSE(
        strict::check(Wire::anthropic,
                      anthropic("kimi-k3", turns("functions.read:0", "functions.read:0", "read"))));

    const auto call = [](Wire wire, std::string_view name, std::string_view arguments) {
        const boost::json::object made{{"name", name}, {"arguments", arguments}};
        if (wire == Wire::openai_responses) {
            auto item = made;
            item["type"] = "function_call";
            item["call_id"] = "a";
            return strict::check(
                wire,
                boost::json::serialize(boost::json::object{
                    {"input",
                     {item,
                      {{"type", "function_call_output"}, {"call_id", "a"}, {"output", "1"}}}}}));
        }
        return strict::check(
            wire,
            boost::json::serialize(boost::json::object{
                {"messages",
                 {{{"role", "assistant"}, {"tool_calls", {{{"id", "a"}, {"function", made}}}}},
                  {{"role", "tool"}, {"tool_call_id", "a"}, {"content", "1"}}}}}));
    };
    for (const auto wire : {Wire::openai_chat, Wire::openai_responses}) {
        CHECK(message_of(call(wire, "multi_tool_use.parallel", "{}"))
                  .ends_with("name': string does not match pattern. Expected a string that matches "
                             "the pattern '^[a-zA-Z0-9_-]+$'."));
        for (const std::string_view arguments : {R"({"path": "a)", "", R"(["a"])", R"("{}")"}) {
            CAPTURE(arguments);
            CHECK(message_of(call(wire, "read", arguments))
                      .starts_with("Failed to parse tool call arguments as JSON: "));
        }
        CHECK_FALSE(call(wire, "read", R"({"path": "a"})"));
    }
}

TEST_CASE("strict: roles, empty text, cache marks", "[fakes]") {
    CHECK(message_of(
              strict::check(Wire::anthropic,
                            anthropic("claude-opus-4-6", R"([{"role":"system","content":"x"}])")))
              .contains("Input should be 'user' or 'assistant'"));
    CHECK(
        message_of(strict::check(
            Wire::anthropic,
            anthropic("claude-opus-4-6",
                      R"([{"role":"user","content":"x"},{"role":"assistant","content":"y"}])"))) ==
        "This model does not support assistant message prefill. The conversation must end with a "
        "user message.");
    CHECK(message_of(strict::check(
              Wire::anthropic,
              anthropic("claude-opus-4-6",
                        R"([{"role":"user","content":[{"type":"text","text":""}]}])"))) ==
          "messages: text content blocks must be non-empty");
    CHECK(message_of(strict::check(
              Wire::anthropic,
              anthropic("claude-opus-4-6",
                        R"([{"role":"user","content":[{"type":"text","text":" \n"}]}])"))) ==
          "messages: text content blocks must contain non-whitespace text");
    CHECK(
        message_of(strict::check(Wire::anthropic,
                                 anthropic("claude-opus-4-6", R"([{"role":"user","content":[]}])")))
            .contains("all messages must have non-empty content"));
    CHECK(
        message_of(strict::check(
            Wire::openai_chat,
            R"({"model":"m","messages":[{"role":"user","content":"x"},{"role":"assistant","content":""}]})")) ==
        "Invalid value for 'content': expected a string, got null.");
    CHECK(message_of(strict::check(Wire::openai_chat,
                                   R"({"model":"m","messages":[{"role":"robot","content":"x"}]})"))
              .starts_with("Invalid value: 'robot'."));

    std::string five =
        R"({"model":"claude-opus-4-6","max_tokens":100,"messages":[{"role":"user","content":[)";
    for (int i = 0; i < 5; ++i) {
        five += std::format(
            R"({}{{"type":"text","text":"t{}","cache_control":{{"type":"ephemeral"}}}})",
            i == 0 ? "" : ",",
            i);
    }
    five += "]}]}";
    CHECK(message_of(strict::check(Wire::anthropic, five)) ==
          "A maximum of 4 blocks with cache_control may be provided. Found 5.");
    five.erase(five.rfind(R"(,"cache_control":{"type":"ephemeral"})"), 37);
    CHECK_FALSE(strict::check(Wire::anthropic, five));

    // A key named cache_control inside a tool's schema or a call's input marks nothing.
    std::string schemas = R"({"model":"claude-opus-4-6","max_tokens":100,"tools":[)";
    for (int i = 0; i < 5; ++i) {
        schemas += std::format(
            R"({}{{"name":"t{}","input_schema":{{"type":"object","properties":{{"cache_control":{{"type":"string"}}}}}}}})",
            i == 0 ? "" : ",",
            i);
    }
    schemas +=
        R"(],"messages":[{"role":"user","content":"go"},{"role":"assistant","content":[{"type":"tool_use","id":"a","name":"t0","input":{"cache_control":"x"}}]},{"role":"user","content":[{"type":"tool_result","tool_use_id":"a","content":[{"type":"text","text":"ok","cache_control":{"type":"ephemeral"}}],"cache_control":{"type":"ephemeral"}}]}]})";
    CHECK_FALSE(strict::check(Wire::anthropic, schemas));
}

TEST_CASE("strict: the dialect of a model call comes from its URL", "[fakes]") {
    CHECK(strict::wire_of("POST", "/v1/messages") == Wire::anthropic);
    CHECK(strict::wire_of("POST", "/api/v1/chat/completions?x=1") == Wire::openai_chat);
    CHECK(strict::wire_of("POST", "/v1/responses") == Wire::openai_responses);
    CHECK_FALSE(strict::wire_of("GET", "/v1/models"));
    CHECK_FALSE(strict::wire_of("POST", "/v1/messages/count_tokens"));
}
