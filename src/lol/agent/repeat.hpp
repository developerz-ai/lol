#pragma once

#include "lol/provider/messages.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A call that brings back, byte for byte, what the same call brought before is answered with one
// line that points at that result (docs/idea/03 § Compaction). The line counts steps, so it holds
// wherever the history is cut from; elision leaves a result alone while a line it keeps points at
// it, and a summary that takes the result away puts it back into the line's place.
namespace lol::agent {

// A shorter result costs about as much as the line.
inline constexpr std::size_t kRepeatMin = 512;

// What of a result can repeat: all of it, but for `bash` not its first line (`exit=0 (12 ms)`).
[[nodiscard]] std::string_view repeatable(std::string_view tool, std::string_view result);

// Steps from the end of `history` (the reply whose calls just ran) up to the newest result that
// holds `body` whole and answered the same call, alone or in a batch; nullopt = none does.
[[nodiscard]] std::optional<std::size_t> steps_to_same(const provider::Messages& history,
                                                       const provider::ToolCall& call,
                                                       std::string_view body);

// The line for `bytes` bytes, `steps` steps above; 0 = above in the same reply.
[[nodiscard]] std::string repeat_line(std::size_t bytes, std::size_t steps);
[[nodiscard]] bool is_repeat_line(std::string_view body);

// The same tool with the same arguments, whatever their order.
[[nodiscard]] bool same_call(const provider::ToolCall& a, const provider::ToolCall& b);

// A result that a line in the messages from `from` on points at: the message it is in, and how
// many bytes the line stands for.
struct Repeated {
    std::size_t at = 0;
    std::size_t bytes = 0;
};

[[nodiscard]] std::vector<Repeated> repeated_in(const provider::Messages& history,
                                                std::size_t from);

// Before the messages in front of `tail` go: each line from `tail` on that points at one of them
// gets the result itself back, the last step's always, older ones while `room` bytes last. What
// does not fit, or came in a batch, says that it is gone.
void bring_repeats_along(provider::Messages& history, std::size_t tail, std::size_t room);

} // namespace lol::agent
