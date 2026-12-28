#pragma once

// Requests that cross every branch of the three encoders, the same on every machine: some by hand,
// any number from a seed. What each one's body is stands in tests/fixtures/encode/bodies.txt
// (provider_encode_test.cpp).

#include "lol/net/digest.hpp"
#include "lol/provider/dialect.hpp"

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::provider::testing {

struct EncodeCase {
    std::string name;
    Endpoint endpoint;
    Request request;
};

inline constexpr std::array kDialects{
    Dialect::anthropic, Dialect::openai_chat, Dialect::openai_responses};

// By its own arithmetic: what std::uniform_int_distribution makes of the same numbers differs from
// one standard library to the next.
class Dice {
public:
    explicit Dice(std::uint64_t seed) : engine_(seed) {}

    [[nodiscard]] std::size_t below(std::size_t n) { return engine_() % n; }

    [[nodiscard]] bool one_in(std::size_t n) { return below(n) == 0; }

    [[nodiscard]] bool coin() { return one_in(2); }

    [[nodiscard]] std::string_view of(std::span<const std::string_view> words) {
        return words[below(words.size())];
    }

private:
    std::mt19937_64 engine_;
};

inline std::string dice_text(Dice& dice) {
    static constexpr std::array<std::string_view, 24> kPieces{
        "int main() {\n\treturn 0;\n}\n",
        "plain words ",
        "\"quoted\" and \\ slashed\\\\",
        "C:\\path\\to",
        "caf\xC3\xA9 ",
        "\xE2\x82\xAC",
        "\xF0\x9F\x8D\x95",
        "\xE2\x80\xA8",
        "\xFF",         // no character at all
        "\xC3",         // the first byte of one, cut
        "\xED\xA0\x80", // a surrogate
        "\xC0\xAF",     // an overlong form
        "\b\f\r\n\t",
        "\x01\x1B[31mred\x1B[0m",
        "\x7F",
        "</script> / ' & <",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        "0123456",
        "\"",
        "\\",
        "\n",
        " ",
        "{\"json\": [1, 2.5, \"x\"]}",
        "\\u00e9"};
    std::string out;
    for (auto left = dice.below(7); left > 0; --left) {
        out += dice.of(kPieces);
        if (dice.one_in(12)) {
            out += '\0';
        }
    }
    return out;
}

inline boost::json::object dice_object(Dice& dice, std::size_t depth);

inline boost::json::value dice_value(Dice& dice, std::size_t depth) {
    static constexpr std::array kDoubles{
        0.5, 1.0, -0.0, 3.14159, 1e300, 1e-7, -2.5e10, 12345678.875, 0.1, 1e21, 5e-324};
    switch (dice.below(depth == 0 ? 7 : 9)) {
    case 0:
        return nullptr;
    case 1:
        return dice.coin();
    case 2:
        return static_cast<std::int64_t>(dice.below(2000)) - 1000;
    case 3:
        return dice.coin() ? std::uint64_t{0xFFFFFFFFFFFFFFFFU} - dice.below(9)
                           : std::uint64_t{0x8000000000000000U};
    case 4:
        return kDoubles.at(dice.below(kDoubles.size()));
    case 5:
    case 6:
        return boost::json::string{dice_text(dice)};
    case 7: {
        boost::json::array out;
        for (auto left = dice.below(4); left > 0; --left) {
            out.push_back(dice_value(dice, depth - 1));
        }
        return out;
    }
    default:
        return dice_object(dice, depth - 1);
    }
}

inline boost::json::object dice_object(Dice& dice, std::size_t depth) {
    static constexpr std::array<std::string_view, 10> kKeys{
        "path", "command", "", "n", "a\"b", "caf\xC3\xA9", "type", "cache_control", "\n", "\xFE"};
    boost::json::object out;
    for (auto left = dice.below(5); left > 0; --left) {
        const auto key = dice.of(kKeys);
        out[key] = dice_value(dice, depth);
    }
    return out;
}

// What a server gave back with its thinking, of every kind: the forms lol tells apart, and what
// only looks like one.
inline std::string dice_signature(Dice& dice) {
    static const std::string kTooDeep = std::string(40, '[') + std::string(40, ']');
    static const std::array<std::string, 16> kSignatures{
        "",
        "EqoBCkgIARABGAIiQL8/+==",
        "mrs1.abc",
        "sig \"with\" \\ and \n",
        R"([{"type":"reasoning.encrypted","data":"c2VhbGVk"}])",
        R"([ {"type" : "reasoning.text", "text":"caf\u00e9 \/ \ud83c\udf55", "n":1.0, "n":2} , 7 ])",
        R"([{"type":"reasoning.summary","summary":"a\nb"},{"type":"reasoning.encrypted","data":""}])",
        "[]",
        "[1, 2",
        kTooDeep,
        R"({"type":"reasoning","id":"rs_1","summary":[],"encrypted_content":"sealed"})",
        R"({ "type":"reasoning" , "summary":[{"type":"summary_text","text":"so\tit is"}], "big":18446744073709551615, "e":1e3 })",
        "{}",
        R"({"type":"reasoning")",
        "{\"bad\":\"\xFF\"}",
        "[\"\xC3\"]"};
    return kSignatures.at(dice.below(kSignatures.size()));
}

inline Part dice_part(Dice& dice, Role role) {
    static constexpr std::array<std::string_view, 5> kIds{
        "call_1", "call_2", "toolu_\"3", "", "c4"};
    static constexpr std::array<std::string_view, 4> kTools{"read", "bash", "pr\n", ""};
    static constexpr std::array<std::string_view, 3> kPhases{"", "commentary", "final_answer"};
    static constexpr std::array<std::string_view, 5> kBroken{
        "", "", "", "{\"path\": \"a", "not json \x02 \"at\\all\" \xFF"};
    // Mostly what a turn of this role is made of; now and then anything.
    std::size_t kind = dice.below(5);
    if (!dice.one_in(8)) {
        static constexpr std::array<std::size_t, 4> kUser{0, 0, 0, 2};
        static constexpr std::array<std::size_t, 4> kAssistant{0, 1, 3, 3};
        static constexpr std::array<std::size_t, 4> kTool{4, 4, 4, 2};
        kind = (role == Role::assistant ? kAssistant
                : role == Role::tool    ? kTool
                                        : kUser)
                   .at(dice.below(4));
    }
    switch (kind) {
    case 0:
        return Text{.text = dice_text(dice), .phase = std::string{dice.of(kPhases)}};
    case 1:
        return Thinking{
            .text = dice_text(dice), .signature = dice_signature(dice), .redacted = dice.one_in(4)};
    case 2:
        return Image{.media_type = dice.coin() ? "image/png" : "image/\"jpeg",
                     .base64 = std::string(dice.below(90), 'Q') + "=="};
    case 3:
        return ToolCall{.id = std::string{dice.of(kIds)},
                        .name = std::string{dice.of(kTools)},
                        .args = dice_object(dice, 3),
                        .raw_args = std::string{dice.of(kBroken)}};
    default:
        return ToolResult{.call_id = std::string{dice.of(kIds)},
                          .content = dice_text(dice),
                          .is_error = dice.one_in(3)};
    }
}

inline Quirks dice_quirks(Dice& dice) {
    return Quirks{
        .max_tokens_field =
            dice.coin() ? MaxTokensField::max_tokens : MaxTokensField::max_completion_tokens,
        .thinking = static_cast<ThinkingFormat>(dice.below(5)),
        .efforts = static_cast<Efforts>(dice.below(3)),
        .effort_none = dice.coin(),
        .over_high = dice.coin(),
        .developer_role = dice.coin(),
        .usage_in_streaming = dice.coin(),
        .non_null_assistant_content = dice.coin(),
        .tools_with_tool_history = dice.coin(),
        .tool_result_name = dice.coin(),
        .assistant_after_tool_result = dice.coin(),
        .mid_convo_system = dice.coin(),
        .replay_reasoning = !dice.one_in(3),
        .reasoning_on_every_turn = dice.coin(),
        .reasoning_details = dice.coin(),
        .keep_thinking = dice.coin(),
        .prompt_cache_key = dice.coin(),
        .cache_options = dice.coin(),
        .cache_marks = !dice.one_in(3),
        .require_parameters = dice.one_in(3),
        .billed_cost = dice.coin(),
        .cache_ttl = dice.coin(),
    };
}

// The case of `seed` in one dialect; the request is the same in all three.
inline EncodeCase dice_case(std::uint64_t seed, Dialect dialect) {
    static constexpr std::array<std::string_view, 9> kModels{"claude-opus-5-5",
                                                             "anthropic/claude-sonnet-4.5",
                                                             "gpt-6.2",
                                                             "openai/gpt-5.1",
                                                             "qwen/qwen3-max",
                                                             "glm-5.4",
                                                             "z-ai/glm-5.4:nitro",
                                                             "alias \"x\"",
                                                             "claude-haiku-4-5"};
    static constexpr std::array<std::string_view, 5> kBases{"https://api.example.com",
                                                            "https://openrouter.ai/api/v1",
                                                            "https://gw.example.com/v4?tenant=1",
                                                            "https://api.openai.com/v1",
                                                            "http://localhost:8000/v1"};
    static constexpr std::array<std::string_view, 4> kAgents{"", "main", "judge", "worker/a"};
    static constexpr std::array<std::int64_t, 5> kMaxTokens{1, 1500, 16384, 32000, 128000};
    static constexpr std::array kRoles{Role::user,
                                       Role::user,
                                       Role::assistant,
                                       Role::assistant,
                                       Role::assistant,
                                       Role::tool,
                                       Role::tool,
                                       Role::tool,
                                       Role::system};
    Dice dice{seed};
    EncodeCase out{.name = std::format("seed-{}", seed), .endpoint = {}, .request = {}};
    auto& endpoint = out.endpoint;
    endpoint.name = "here";
    endpoint.base_url = dice.of(kBases);
    endpoint.key = "k";
    endpoint.dialect = dialect;
    endpoint.bearer = dice.coin();
    endpoint.quirks = dice_quirks(dice);
    if (dice.one_in(3)) {
        endpoint.openrouter_routing = {{"sort", "price"}};
        if (dice.coin()) { // erasing `sort` then moves the last one to its place
            endpoint.openrouter_routing["order"] = {"a", "b"};
            endpoint.openrouter_routing["data_collection"] = "allow";
            endpoint.openrouter_routing["zdr"] = true;
        }
    }
    if (dice.one_in(4)) {
        endpoint.thinking = dice.coin() ? ThinkingForm::adaptive : ThinkingForm::budget;
    }
    if (dice.one_in(4)) {
        endpoint.stands_for = dice.of(kModels);
    }

    auto& request = out.request;
    request.model = dice.of(kModels);
    request.system = dice.one_in(4) ? "" : dice_text(dice);
    request.system_tail = dice.coin() ? "" : dice_text(dice);
    for (auto left = dice.below(4); left > 0; --left) {
        request.tools.push_back({.name = std::format("tool_{}", left),
                                 .description = dice_text(dice),
                                 .schema = dice_object(dice, 3)});
    }
    request.max_tokens = kMaxTokens.at(dice.below(kMaxTokens.size()));
    request.reasoning = static_cast<Reasoning>(dice.below(6));
    request.reasons = dice.coin();
    request.deny_data_collection = dice.one_in(3);
    request.agent = dice.of(kAgents);
    if (dice.one_in(4)) {
        request.thinking_form = dice.coin() ? ThinkingForm::adaptive : ThinkingForm::budget;
    }
    request.session_secret = dice.coin() ? "" : "a secret";
    request.cache = !dice.one_in(4);
    request.cache_hour = dice.coin();
    for (auto left = dice.below(14); left > 0; --left) {
        Message m{.role = kRoles.at(dice.below(kRoles.size())),
                  .provider = dice.one_in(4) ? "there" : "here"};
        for (auto parts = dice.below(5); parts > 0; --parts) {
            m.parts.push_back(dice_part(dice, m.role));
        }
        request.messages.push_back(std::move(m));
    }
    return out;
}

// Cases a person can read, each in the three dialects.
inline std::vector<EncodeCase> hand_cases(Dialect dialect) {
    const Endpoint plain{
        .name = "here", .base_url = "https://api.example.com/v1", .key = "k", .dialect = dialect};
    const auto thinks = [dialect](std::string_view text) {
        const auto* const signature = dialect == Dialect::anthropic ? "sig"
                                      : dialect == Dialect::openai_chat
                                          ? R"([{"type":"reasoning.encrypted","data":"x"}])"
                                          : R"({"type":"reasoning","encrypted_content":"x"})";
        return Thinking{.text = std::string{text}, .signature = signature};
    };
    const std::vector<ToolDef> tools{
        {.name = "read",
         .description = "Reads a file.",
         .schema = {{"type", "object"}, {"properties", {{"path", {{"type", "string"}}}}}}},
        {.name = "bash", .description = "Runs \"it\".", .schema = {{"type", "object"}}}};

    // A tool loop as they mostly are, of a model whose cache goes by marks.
    EncodeCase loop{"loop", plain, Request{.model = "claude-opus-5-5"}};
    loop.endpoint.quirks.cache_marks = true;
    loop.endpoint.quirks.replay_reasoning = true;
    loop.endpoint.quirks.reasoning_details = true;
    loop.request.system = "You are lol.";
    loop.request.system_tail = "Today is Monday.";
    loop.request.tools = tools;
    loop.request.reasoning = Reasoning::high;
    loop.request.reasons = true;
    loop.request.session_secret = "a secret";
    loop.request.messages = {
        Message{.role = Role::user, .parts = {Text{"Fix\nit."}}},
        Message{.role = Role::assistant,
                .parts = {thinks("Let me look."),
                          Text{.text = "Looking.", .phase = "commentary"},
                          ToolCall{.id = "c1", .name = "read", .args = {{"path", "a.cpp"}}},
                          ToolCall{.id = "c2",
                                   .name = "bash",
                                   .args = {{"command", "echo \"hi\" > 'x'\n"}, {"n", 2.5}}}},
                .provider = "here"},
        Message{.role = Role::tool,
                .parts = {ToolResult{.call_id = "c1", .content = "int a;\n"},
                          ToolResult{.call_id = "c2", .content = "no\t\"hi\"", .is_error = true}}},
        Message{.role = Role::assistant,
                .parts = {ToolCall{.id = "c3", .name = "read", .raw_args = "{\"path\": \"b"}},
                .provider = "here"},
        Message{.role = Role::tool, .parts = {ToolResult{.call_id = "c3", .content = "cut"}}}};

    // Pictures: the user's, one a tool returned with a text and one without, and what follows them.
    EncodeCase pictures{"pictures", loop.endpoint, Request{.model = "claude-opus-5-5"}};
    const Image picture{.media_type = "image/png", .base64 = "iVBORw0KGgo="};
    pictures.request.cache_hour = true;
    pictures.request.messages = {
        Message{.role = Role::user, .parts = {Text{"Look: "}, picture, Text{}, Text{"there"}}},
        Message{
            .role = Role::assistant,
            .parts = {ToolCall{.id = "c1", .name = "read"}, ToolCall{.id = "c2", .name = "read"}}},
        Message{.role = Role::tool,
                .parts = {ToolResult{.call_id = "c1", .content = "a.png"},
                          picture,
                          picture,
                          ToolResult{.call_id = "c2"}}},
        Message{.role = Role::tool, .parts = {picture}},
        Message{.role = Role::user, .parts = {picture}},
        Message{.role = Role::assistant, .parts = {Text{"Seen."}}},
        Message{.role = Role::user, .parts = {picture, Text{"And this?"}}}};

    // Turns that say nothing, turns that become one, bytes that are no character, control ones.
    EncodeCase edges{"edges", plain, Request{.model = "gpt-6.2"}};
    edges.request.system_tail = "tail \x01\x7F\xC3";
    edges.request.max_tokens = 1500;
    edges.request.reasoning = Reasoning::max;
    edges.request.messages = {
        Message{.role = Role::user, .parts = {Text{}}},
        Message{.role = Role::user, .parts = {Text{"one\xFF"}}},
        Message{.role = Role::assistant,
                .parts = {Thinking{.text = "another's", .signature = "sig"}},
                .provider = "there"},
        Message{.role = Role::system, .parts = {Text{"caf\xC3\xA9 "}, Text{"\xF0\x9F\x8D\x95"}}},
        Message{.role = Role::assistant,
                .parts = {ToolCall{.id = "c1",
                                   .name = "read",
                                   .args = {{"big", std::uint64_t{18446744073709551615U}},
                                            {"small", -7},
                                            {"none", nullptr},
                                            {"all", {true, 1e300, boost::json::object{}}},
                                            {"\"k\"\n", boost::json::array{}}}}}},
        Message{.role = Role::tool, .parts = {ToolResult{.call_id = "c1", .content = "\x1B[0m"}}},
        Message{.role = Role::user, .parts = {Text{"two"}}}};

    // A gateway with every wish there is.
    EncodeCase gateway{"gateway", plain, loop.request};
    gateway.endpoint.base_url = "https://openrouter.ai/api/v1";
    gateway.endpoint.stands_for = "gpt-5.6";
    gateway.endpoint.openrouter_routing = {{"sort", "price"}, {"only", {"a"}}, {"zdr", true}};
    gateway.endpoint.quirks = {.max_tokens_field = MaxTokensField::max_completion_tokens,
                               .thinking = ThinkingFormat::openrouter,
                               .developer_role = true,
                               .non_null_assistant_content = true,
                               .tool_result_name = true,
                               .assistant_after_tool_result = true,
                               .replay_reasoning = true,
                               .prompt_cache_key = true,
                               .cache_options = true,
                               .require_parameters = true};
    gateway.request.model = "auto:nitro";
    gateway.request.deny_data_collection = true;
    gateway.request.agent = "worker/a";
    gateway.request.messages.push_back(Message{.role = Role::user, .parts = {Text{"Go on."}}});
    return {loop, pictures, edges, gateway};
}

// All of a request that the server sees: the request line, the headers, the body.
inline std::string wire(const net::Request& request) {
    std::string out = request.url + '\n';
    for (const auto& header : request.headers) {
        out += header.name + ": " + header.value + '\n';
    }
    return out + '\n' + request.body;
}

inline std::string short_hash(std::string_view bytes) {
    const auto hash = net::sha256_of(bytes);
    std::string out;
    for (const auto byte : std::span{hash}.first(8)) {
        std::format_to(std::back_inserter(out), "{:02x}", byte);
    }
    return out;
}

} // namespace lol::provider::testing
