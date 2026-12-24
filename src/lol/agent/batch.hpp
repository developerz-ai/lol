#pragma once

// `batch` (contracts § 3): several tool calls in one, for a model that sends one call per reply.
// It is no tool of its own: the loop opens it into the calls it carries, runs them as if the model
// had sent them side by side (every guard, cap and record per call), and closes their results
// into the batch's one result.

#include "lol/agent/ports.hpp"
#include "lol/provider/message.hpp"
#include "lol/tools/builtin.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent {

inline constexpr std::size_t kBatchMaxCalls = tools::kBatchMaxCalls;
// A call the model sent by itself, not inside a batch.
inline constexpr std::size_t kNoBatch = static_cast<std::size_t>(-1);

// Whether a call ran, or was skipped: an earlier edit or write of its batch failed, or a command
// before it let go for a line of the user's (CallOutcome::let_go).
enum class Ran : std::uint8_t { ran, skipped };

// The name, as a model may spell it (`Batch`), or the one GPT models are trained on
// (`multi_tool_use.parallel`).
[[nodiscard]] bool is_batch(std::string_view name);

// The calls `batch` carries, in order, with ids `<batch id>#<n>`; or why none of them may run
// (no calls, too many, one that names no tool, a batch inside it). Arguments that are a JSON string
// are parsed; text that is no JSON stays a string, for the toolbox to refuse.
[[nodiscard]] std::expected<std::vector<provider::ToolCall>, std::string>
open_batch(const provider::ToolCall& batch);

// A reply's calls with every batch that opens replaced by the calls it carries, in order. A batch
// that cannot open stays itself.
struct Opened {
    std::vector<provider::ToolCall> calls;
    std::vector<std::size_t> batch_of; // per call: the batch (a reply call) it is in, or kNoBatch
    std::vector<std::size_t> first_of; // per reply call, then one past the end: its first call
};

// `offered`: the agent has the batch tool; without it a call named so is one like any other.
[[nodiscard]] Opened open_reply(std::span<const provider::ToolCall> reply, bool offered);

// Bytes close_batch adds around the results of the batched calls (labels and separators): the
// step's output budget keeps room for them.
[[nodiscard]] std::size_t label_bytes(const Opened& opened);

// What a call of a batch says when an earlier `edit` or `write` of it (number `failed`, from 1)
// failed: it did not run.
[[nodiscard]] CallOutcome skipped_in_batch(const provider::ToolCall& call, std::size_t failed);

// The batch's one result: each call's result in order under `[<n> <tool>]` (`· error`,
// `· skipped`), then their pictures, which belong right behind it. Moves out of `outcomes`.
struct Closed {
    provider::ToolResult result;
    std::vector<provider::Image> images;
};

[[nodiscard]] Closed close_batch(const provider::ToolCall& batch,
                                 std::span<const provider::ToolCall> calls,
                                 std::span<CallOutcome> outcomes,
                                 std::span<const Ran> ran);

} // namespace lol::agent
