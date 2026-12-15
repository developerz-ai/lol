#pragma once

#include "lol/provider/message.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// Small helpers over the contract message model, shared by the loop, judge and compaction.
namespace lol::agent {

[[nodiscard]] provider::Message user_message(std::string text);

// The concatenated Text parts of a message.
[[nodiscard]] std::string text_of(const provider::Message& message);

[[nodiscard]] std::vector<const provider::ToolCall*>
tool_calls_of(const provider::Message& message);

// True when every part is a ToolResult (the user turn that answers a tool step).
[[nodiscard]] bool is_tool_result_turn(const provider::Message& message);

// Bytes the message puts on the wire, roughly: text, args and results.
[[nodiscard]] std::size_t wire_bytes(const provider::Message& message);

// First line of `text`, at most `max` bytes.
[[nodiscard]] std::string_view first_line(std::string_view text, std::size_t max = 160);

// Appends `<lol-reminder>` text to the last tool result of the message (contracts § 3
// reminders channel). Returns false when the message has no tool result.
bool append_to_last_result(provider::Message& message, std::string_view text);

} // namespace lol::agent
