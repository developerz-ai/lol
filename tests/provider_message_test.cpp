#include "lol/provider/events.hpp"
#include "lol/provider/json_util.hpp"
#include "lol/provider/message.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>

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

TEST_CASE("a parsed message owns its tool args", "[provider][message]") {
    // The text is parsed in an arena that is gone when parse_message() returns.
    const auto back = parse_message(boost::json::serialize(to_json(full_message())));
    REQUIRE(back.has_value());
    const auto& call = std::get<ToolCall>(back->parts.at(4));
    CHECK(*call.args.storage() == *boost::json::storage_ptr{});
    CHECK(call.args.at("path") == "a.txt");
}

TEST_CASE("tool args at the nesting limit still round-trip through the store form",
          "[provider][message]") {
    const auto nested = [](std::size_t depth) {
        std::string args;
        for (std::size_t i = 0; i < depth; ++i) {
            args += R"({"a":)";
        }
        args += "1";
        args.append(depth, '}');
        return args;
    };
    Assembler too_deep;
    too_deep.on_event(ToolCallStart{"c1", "bash"});
    too_deep.on_event(ToolCallArgsDelta{"c1", nested(kMaxArgsDepth + 1)});
    CHECK_FALSE(std::get<ToolCall>(too_deep.take().parts.at(0)).raw_args.empty());

    Assembler a;
    a.on_event(ToolCallStart{"c1", "bash"});
    a.on_event(ToolCallArgsDelta{"c1", nested(kMaxArgsDepth)});
    const auto message = a.take();
    REQUIRE(std::get<ToolCall>(message.parts.at(0)).raw_args.empty());
    const auto back = parse_message(boost::json::serialize(to_json(message)));
    REQUIRE(back.has_value());
    CHECK(*back == message);
    CHECK_FALSE(parse_message("{").has_value());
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

TEST_CASE("assembler: adjacent thinking blocks keep their own signatures and payloads",
          "[provider][assembler]") {
    Assembler a;
    a.on_event(ThinkingDelta{.signature = "a", .redacted = true, .block_start = true});
    a.on_event(ThinkingDelta{.signature = "b", .redacted = true, .block_start = true});
    a.on_event(ThinkingDelta{.text = "one", .block_start = true});
    a.on_event(ThinkingDelta{.signature = "s1"});
    a.on_event(ThinkingDelta{.text = "two", .block_start = true});
    a.on_event(ThinkingDelta{.text = " more"});
    const auto m = a.take();
    REQUIRE(m.parts.size() == 4);
    CHECK(std::get<Thinking>(m.parts[0]) == Thinking{.signature = "a", .redacted = true});
    CHECK(std::get<Thinking>(m.parts[1]) == Thinking{.signature = "b", .redacted = true});
    CHECK(std::get<Thinking>(m.parts[2]) == Thinking{.text = "one", .signature = "s1"});
    CHECK(std::get<Thinking>(m.parts[3]) == Thinking{.text = "two more"});
}

TEST_CASE("assembler: many parallel calls keep start order and their own args",
          "[provider][assembler]") {
    Assembler a;
    constexpr int kCalls = 200;
    for (int i = 0; i < kCalls; ++i) {
        a.on_event(ToolCallStart{"c" + std::to_string(i), "read"});
    }
    for (int i = kCalls - 1; i >= 0; --i) {
        const auto id = "c" + std::to_string(i);
        a.on_event(ToolCallArgsDelta{id, R"({"n":)" + std::to_string(i) + "}"});
        a.on_event(ToolCallEnd{id});
    }
    a.on_event(ToolCallStart{"c0", "again"}); // a repeated start is ignored
    const auto m = a.take();
    REQUIRE(m.parts.size() == kCalls);
    for (int i = 0; i < kCalls; ++i) {
        const auto& call = std::get<ToolCall>(m.parts[static_cast<std::size_t>(i)]);
        CHECK(call.id == "c" + std::to_string(i));
        CHECK(call.args.at("n") == i);
    }
}

TEST_CASE("is_output counts only model output", "[provider][assembler]") {
    CHECK_FALSE(is_output(TextDelta{""})); // an empty block start is not a first byte
    CHECK_FALSE(is_output(ThinkingDelta{.block_start = true}));
    CHECK_FALSE(is_output(ToolCallArgsDelta{"c1", ""}));
    CHECK(is_output(TextDelta{"x"}));
    CHECK(is_output(ThinkingDelta{.text = "t"}));
    CHECK(is_output(ThinkingDelta{.signature = "s"}));
    CHECK(is_output(ToolCallArgsDelta{"c1", "{"}));
    CHECK(is_output(ToolCallStart{}));
    CHECK_FALSE(is_output(UsageEvent{}));
    CHECK_FALSE(is_output(Stop{}));
    CHECK_FALSE(is_output(ProviderError{}));
}

TEST_CASE("json: a request is written as Boost writes it, byte for byte", "[provider]") {
    std::mt19937 dice{7};
    const auto up_to = [&](unsigned n) { return dice() % (n + 1); };
    // Every byte at every place of the eight that are looked at together, and what is around it.
    for (unsigned byte = 0; byte < 256; ++byte) {
        for (std::size_t at = 0; at < 17; ++at) {
            std::string text(17, 'a');
            text[at] = static_cast<char>(byte);
            for (std::size_t size = at + 1; size <= text.size(); ++size) {
                const boost::json::value v(boost::json::string_view{text.data(), size});
                REQUIRE(json::serialized(v) == boost::json::serialize(v));
            }
        }
    }
    for (int round = 0; round < 200; ++round) {
        std::string text;
        for (auto left = up_to(200); left > 0; --left) { // half of it is what JSON escapes
            text += static_cast<char>(up_to(1) == 0 ? up_to(255) : up_to(0x22));
        }
        const boost::json::object nested{{text, {1, -2, 0.5, 1e300, true, nullptr, text}},
                                         {"", boost::json::object{}},
                                         {"most", std::uint64_t{0xFFFFFFFFFFFFFFFFU}},
                                         {"none", boost::json::array{}}};
        const boost::json::value v{nested, text};
        REQUIRE(json::serialized(v) == boost::json::serialize(v));
        REQUIRE(json::serialized(nested) == boost::json::serialize(nested));
    }
}
