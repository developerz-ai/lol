#pragma once

// The one internal message model every dialect maps onto (docs/idea/15-contracts.md § 1).

#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace lol::provider {

enum class Role : std::uint8_t { system, user, assistant, tool };

// `phase` is what the producer called the text, where it says so (GPT: `commentary` before a call,
// `final_answer`): it goes back to that provider, or a preamble is taken for the answer.
struct Text {
    std::string text{};
    std::string phase{};

    bool operator==(const Text&) const = default;
};

// Kept and replayed to the provider that produced it; dropped for any other provider.
// `redacted` = an Anthropic `redacted_thinking` block, whose opaque payload is in `signature`.
struct Thinking {
    std::string text{};
    std::string signature{};
    bool redacted = false;

    bool operator==(const Thinking&) const = default;
};

// The producer refuses this thinking behind any other system prompt, tools or messages than those
// it was made after: Claude's signed blocks, also by way of OpenRouter. Every other model's (GPT's
// sealed items, plain reasoning) stays good when they change.
[[nodiscard]] bool bound_to_prefix(const Thinking& thinking);

struct Image {
    std::string media_type{};
    std::string base64{};

    bool operator==(const Image&) const = default;
};

// `raw_args` holds the streamed argument text only when it did not parse as a JSON object;
// the agent's tool-call repair (contracts § 3) decides what to do with it.
struct ToolCall {
    std::string id{};
    std::string name{};
    boost::json::object args{};
    std::string raw_args{};

    bool operator==(const ToolCall&) const = default;
};

struct ToolResult {
    std::string call_id{};
    std::string content{};
    bool is_error = false;

    bool operator==(const ToolResult&) const = default;
};

using Part = std::variant<Text, Thinking, Image, ToolCall, ToolResult>;

// `in` counts input tokens that were neither read from nor written to the prompt cache
// (Anthropic's meaning); OpenAI-style totals are split into `in` + `cache_read` on decode.
struct Usage {
    std::int64_t in = 0;
    std::int64_t out = 0;
    std::int64_t cache_read = 0;
    std::int64_t cache_write = 0;
    // Of cache_write, the tokens written to the one-hour cache: priced at twice the input price,
    // not the five-minute 1.25 times.
    std::int64_t cache_write_hour = 0;
    // What the server says it charged for the call, in USD, where one says so
    // (Quirks::billed_cost): it beats any list price. A sum has it only when both sides do; it is
    // not stored with the message, the usage table has the cost.
    std::optional<double> cost_usd{};

    bool operator==(const Usage&) const = default;

    Usage& operator+=(const Usage& other) {
        in += other.in;
        out += other.out;
        cache_read += other.cache_read;
        cache_write += other.cache_write;
        cache_write_hour += other.cache_write_hour;
        cost_usd =
            cost_usd && other.cost_usd ? std::optional{*cost_usd + *other.cost_usd} : std::nullopt;
        return *this;
    }
};

enum class StopReason : std::uint8_t { end_turn, tool_use, max_tokens, refusal, error };

// `provider` names the endpoint that produced an assistant message (empty for other roles):
// thinking replay keys on it. `stop` is why the assistant turn ended.
struct Message {
    Role role = Role::user;
    std::vector<Part> parts{};
    std::string model{};
    std::string provider{};
    Usage usage{};
    StopReason stop = StopReason::end_turn;

    bool operator==(const Message&) const = default;
};

[[nodiscard]] std::string_view to_string(Role role);
[[nodiscard]] std::string_view to_string(StopReason reason);

// Nesting a model may use in tool arguments, and what the store form adds around them
// (message → parts → part → args): every message the assembler accepts can be stored and read
// back through parse_message().
inline constexpr std::size_t kMaxArgsDepth = 32;
inline constexpr std::size_t kMaxMessageDepth = kMaxArgsDepth + 4;

// Store form (`messages.content_json`, contracts § 11). Round-trips exactly.
[[nodiscard]] boost::json::value to_json(const Message& message);

struct DecodeError {
    std::string message{};
};

[[nodiscard]] std::expected<Message, DecodeError> message_from_json(const boost::json::value& json);

// Parses the store text with kMaxMessageDepth, then message_from_json().
[[nodiscard]] std::expected<Message, DecodeError> parse_message(std::string_view text);

// Convenience: all text parts concatenated.
[[nodiscard]] std::string text_of(const Message& message);

} // namespace lol::provider
