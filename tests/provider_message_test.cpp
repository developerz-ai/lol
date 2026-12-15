#include "lol/provider/events.hpp"
#include "lol/provider/message.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace lol::provider;

namespace {

Message full_message() {
    return Message{.role = Role::assistant,
                   .parts = {Thinking{.text = "plan", .signature = "sig"},
                             Thinking{.signature = "opaque", .redacted = true},
                             Text{"hello"},
                             Image{.media_type = "image/png", .base64 = "iVBOR"},
                             ToolCall{.id = "t1", .name = "read", .args = {{"path", "a.txt"}}},
                             ToolCall{.id = "t2", .name = "bash", .raw_args = "{not json"},
                             ToolResult{.call_id = "t0", .content = "exit=1", .is_error = true}},
                   .model = "m",
                   .provider = "p",
                   .usage = {.in = 1, .out = 2, .cache_read = 3, .cache_write = 4},
                   .stop = StopReason::tool_use};
}

} // namespace

TEST_CASE("message_from_json rejects what it cannot read", "[provider][message]") {
    CHECK_FALSE(message_from_json(boost::json::parse("[]")).has_value());
    CHECK_FALSE(
        message_from_json(boost::json::parse(R"({"role":"robot","stop":"end_turn","parts":[]})"))
            .has_value());
    CHECK_FALSE(
        message_from_json(boost::json::parse(R"({"role":"user","stop":"later","parts":[]})"))
            .has_value());
    CHECK_FALSE(
        message_from_json(boost::json::parse(R"({"role":"user","stop":"end_turn"})")).has_value());
    const auto unknown = message_from_json(
        boost::json::parse(R"({"role":"user","stop":"end_turn","parts":[{"type":"video"}]})"));
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().message == "unknown part type \"video\"");
}

TEST_CASE("a message round-trips through its store JSON exactly", "[provider][message]") {
    const auto original = full_message();
    const auto text = boost::json::serialize(to_json(original));
    const auto back = message_from_json(boost::json::parse(text));
    REQUIRE(back.has_value());
    CHECK(*back == original);
}

TEST_CASE("text_of joins only text parts", "[provider][message]") {
    CHECK(text_of(full_message()) == "hello");
    CHECK(text_of(Message{.parts = {Text{"a"}, ToolResult{}, Text{"b"}}}) == "ab");
}

TEST_CASE("assembler: unparsable tool args are kept raw, not dropped", "[provider][assembler]") {
    Assembler a;
    a.on_event(ToolCallStart{"c1", "bash"});
    a.on_event(ToolCallArgsDelta{"c1", R"({"command": "ls")"});
    a.on_event(ToolCallEnd{"c1"});
    a.on_event(Stop{StopReason::tool_use});
    const auto m = a.take();
    REQUIRE(m.parts.size() == 1);
    const auto& call = std::get<ToolCall>(m.parts[0]);
    CHECK(call.args.empty());
    CHECK(call.raw_args == R"({"command": "ls")");
}

TEST_CASE("assembler: a provider error marks the message failed", "[provider][assembler]") {
    Assembler a;
    a.on_event(ProviderError{529, "overloaded"});
    CHECK(a.failed());
    CHECK_FALSE(a.stopped());
    CHECK(a.take().stop == StopReason::error);
}

TEST_CASE("assembler joins deltas into parts in arrival order", "[provider][assembler]") {
    Assembler a;
    a.on_event(ThinkingDelta{.text = "think "});
    a.on_event(ThinkingDelta{.text = "more"});
    a.on_event(ThinkingDelta{.signature = "s1"});
    a.on_event(TextDelta{"Hel"});
    a.on_event(TextDelta{""});
    a.on_event(TextDelta{"lo"});
    a.on_event(ToolCallStart{"c1", "read"});
    a.on_event(ToolCallStart{"c2", "grep"});
    a.on_event(ToolCallArgsDelta{"c2", R"({"pattern":)"});
    a.on_event(ToolCallArgsDelta{"c1", R"({"path":"x"})"});
    a.on_event(ToolCallArgsDelta{"c2", R"("y"})"});
    a.on_event(ToolCallEnd{"c1"});
    a.on_event(UsageEvent{{.in = 5, .cache_read = 9}});
    a.on_event(UsageEvent{{.out = 7}});
    a.on_event(Stop{StopReason::tool_use});
    CHECK(a.stopped());

    const auto m = a.take(); // c2 is still open: take() closes it
    REQUIRE(m.parts.size() == 4);
    CHECK(std::get<Thinking>(m.parts[0]) == Thinking{.text = "think more", .signature = "s1"});
    CHECK(std::get<Text>(m.parts[1]).text == "Hello");
    CHECK(std::get<ToolCall>(m.parts[2]).args == boost::json::object{{"path", "x"}});
    CHECK(std::get<ToolCall>(m.parts[3]).args == boost::json::object{{"pattern", "y"}});
    CHECK(m.usage == Usage{.in = 5, .out = 7, .cache_read = 9});
    CHECK(m.stop == StopReason::tool_use);
    CHECK(m.role == Role::assistant);

    const auto empty = a.take();
    CHECK(empty.parts.empty());
    CHECK_FALSE(a.stopped());
}

TEST_CASE("assembler: a tool call with no args gets an empty object", "[provider][assembler]") {
    Assembler a;
    a.on_event(ToolCallStart{"c", "todo"});
    a.on_event(ToolCallEnd{"c"});
    const auto m = a.take();
    const auto& call = std::get<ToolCall>(m.parts[0]);
    CHECK(call.args.empty());
    CHECK(call.raw_args.empty());
}

TEST_CASE("is_output counts only model output", "[provider][assembler]") {
    CHECK(is_output(TextDelta{"x"}));
    CHECK(is_output(ThinkingDelta{}));
    CHECK(is_output(ToolCallStart{}));
    CHECK_FALSE(is_output(UsageEvent{}));
    CHECK_FALSE(is_output(Stop{}));
    CHECK_FALSE(is_output(ProviderError{}));
}
