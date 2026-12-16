#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace lol::e2e {

// What one recorded model turn says, block by block.
struct Say {
    std::string text;
};

struct Call {
    std::string id;
    std::string name;
    std::string input_json; // a JSON object, e.g. R"({"command":"./test.sh"})"
};

using Block = std::variant<Say, Call>;

// A JSON string literal (quotes included) for `text`.
[[nodiscard]] std::string json_quote(std::string_view text);

// One Anthropic Messages stream (contracts § 2): message_start, a content block per Block
// (text in two deltas, tool input in two input_json_delta fragments so the client must
// assemble them), message_delta with the stop reason (tool_use when any Call, else end_turn)
// and usage, message_stop.
[[nodiscard]] std::string anthropic_sse(std::span<const Block> blocks, std::string_view model);

// The body of GET /v1/models listing `models` (Anthropic shape, which OpenAI-style parsers
// read too: {"data":[{"id":…}]}).
[[nodiscard]] std::string models_json(std::span<const std::string> models,
                                      std::optional<double> usd_per_million = std::nullopt);

} // namespace lol::e2e
