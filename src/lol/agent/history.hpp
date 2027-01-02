#pragma once

#include "lol/provider/message.hpp"
#include "lol/provider/messages.hpp"
#include "lol/tools/result.hpp"

#include <cstddef>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Small helpers over the contract message model, shared by the loop, judge and compaction.
namespace lol::agent {

[[nodiscard]] provider::Message user_message(std::string text);
// User turns never stand side by side: what comes after an unanswered one joins it.
void add_user_text(provider::Messages& history, std::string text);

[[nodiscard]] std::vector<const provider::ToolCall*>
tool_calls_of(const provider::Message& message);

// The string at `key`; empty when it is missing or not a string.
[[nodiscard]] std::string string_arg(const boost::json::object& args, std::string_view key);
[[nodiscard]] std::string string_arg(const provider::ToolCall& call, std::string_view key);

[[nodiscard]] std::string join(std::span<const std::string> items, std::string_view sep);

// True when every part is a ToolResult (the user turn that answers a tool step).
[[nodiscard]] bool is_tool_result_turn(const provider::Message& message);

// The most a picture costs in input tokens: providers scale it to ~1568 px a side, which is
// ~4.8k tokens however big the file was.
inline constexpr std::size_t kImageTokens = 4784;

// Bytes the message puts on the wire, roughly: text, args and results; a picture as the bytes
// worth its tokens.
[[nodiscard]] std::size_t wire_bytes(const provider::Message& message);

using tools::utf8_prefix;

// Images become a line that says so: for a model that cannot see them, and for lol.db. False: the
// message (or no message) had any, and nothing changed.
bool drop_images(provider::Message& message, std::string_view note);
bool drop_images(provider::Messages& messages, std::size_t at, std::string_view note);
bool drop_images(provider::Messages& messages, std::string_view note);
// The pictures of the oldest messages that have any, until so many bytes of them are gone (0: half
// of all there are), and the thinking that is bound to what stood there. How many pictures went.
std::size_t
drop_oldest_images(provider::Messages& messages, std::size_t bytes, std::string_view note);

// First line of `text`, at most `max` bytes, cut on a character boundary.
[[nodiscard]] std::string_view first_line(std::string_view text, std::size_t max = 160);
// The same without the blanks and empty lines before it, to show: `…` says there is more.
[[nodiscard]] std::string opening(std::string_view text, std::size_t max = 160);

// Lower case, each run of whitespace one space: to find a quote again that somebody typed anew.
[[nodiscard]] std::string folded(std::string_view text);

// Its words, folded and without what is around them; short ones (`a`, `to`) only with a digit: to
// see whether a text says again, in other words, what another said.
[[nodiscard]] std::set<std::string> words_of(std::string_view text);
// How much of `part` stands in `whole`, in percent of its words; 100 for no words.
[[nodiscard]] std::size_t said_in(const std::set<std::string>& part,
                                  const std::set<std::string>& whole);

// Appends `<lol-reminder>` text to the last tool result of the message (contracts § 3
// reminders channel). Returns false when the message has no tool result.
bool append_to_last_result(provider::Message& message, std::string_view text);

// Drops the thinking that is bound to its prefix (provider::bound_to_prefix) from message `from` on
// (0 = all). It is valid only behind the exact bytes it was produced after: once lol rewrites
// message i (an elision, a summary) or the system prompt or tools (from = 0), replaying it is
// refused with a 400. Every other model's stays: it is its train of thought.
// Returns how many parts were dropped.
std::size_t strip_thinking_from(provider::Messages& history, std::size_t from);

// Drops every Thinking part, whoever made it: a provider refused them.
std::size_t strip_all_thinking(provider::Messages& history);

} // namespace lol::agent
