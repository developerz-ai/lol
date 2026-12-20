#pragma once

#include <cstdint>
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

// A thinking block, signed by the strict checker (tests/support/strict_wire.hpp): sent back
// behind anything but the request it answered, a strict fake refuses it as the vendor does.
struct Think {
    std::string text;
};

using Block = std::variant<Say, Call, Think>;

// A JSON string literal (quotes included) for `text`.
[[nodiscard]] std::string json_quote(std::string_view text);

// One Anthropic Messages stream (contracts § 2): message_start, a content block per Block
// (text in two deltas, tool input in two input_json_delta fragments so the client must
// assemble them, thinking as a thinking_delta and a signature_delta), message_delta with the
// stop reason (tool_use when any Call, else end_turn) and usage, message_stop. A Think is
// signed for `request_body`, the request this stream answers.
[[nodiscard]] std::string anthropic_sse(std::span<const Block> blocks,
                                        std::string_view model,
                                        std::string_view request_body = {});

// The body of GET /v1/models listing `models` (Anthropic shape, which OpenAI-style parsers
// read too: {"data":[{"id":…}]}), with a price and a context window when given; `reasoning`
// lists "reasoning" among its supported_parameters, as models.dev and OpenRouter say it.
[[nodiscard]] std::string models_json(std::span<const std::string> models,
                                      std::optional<double> usd_per_million = std::nullopt,
                                      std::optional<std::int64_t> context = std::nullopt,
                                      bool reasoning = false);

} // namespace lol::e2e
