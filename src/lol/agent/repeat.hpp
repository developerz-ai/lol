#pragma once

#include "lol/provider/messages.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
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

// What a call found, for whether it found anything new since it last ran: a hash of its result, in
// whatever order the lines came (tests side by side), without what is another at each run of the
// same thing: how long it took and when it was, addresses, numbers of four digits or more (a pid, a
// port, a seed), names that a program drew (a container's id, a UUID), where in a temp directory it
// worked, and the call's own id, which its log is named by. `temp`: $TMPDIR, beside the usual ones.
[[nodiscard]] std::uint64_t
gist(std::string_view result, std::string_view call_id, std::string_view temp = {});

// The bytes of one result of a step that can repeat, and where they stand in it.
struct Body {
    std::uint64_t call = 0; // the call's fingerprint
    std::uint64_t key = 0;  // of the call and the bytes; 0: nothing in it can repeat
    std::size_t from = 0;
    std::size_t size = 0;
    bool line = false; // a line stands there instead

    [[nodiscard]] std::string_view in(std::string_view result) const {
        return result.substr(std::min(from, result.size()), size);
    }
};

// Where the history holds what each call brought. An entry is only a place to look: the line is
// given when the very bytes stand there now, else the result is.
class Brought {
public:
    // The result with `body` is part of message `at`.
    void note(const Body& body, std::size_t at) { at_.insert_or_assign(body.key, at); }

    // Steps from the end of `history` (the reply whose calls just ran) up to the result with the
    // same `bytes` for the same call, alone or in a batch; nullopt = it is not there.
    [[nodiscard]] std::optional<std::size_t> steps_to(const provider::Messages& history,
                                                      const provider::ToolCall& call,
                                                      std::string_view tool,
                                                      std::uint64_t key,
                                                      std::string_view bytes) const;

    // The messages moved.
    void clear() { at_.clear(); }

private:
    std::unordered_map<std::uint64_t, std::size_t> at_; // Body::key → message
};

// The line for `bytes` bytes, `steps` steps above; 0 = above in the same reply.
[[nodiscard]] std::string repeat_line(std::size_t bytes, std::size_t steps);
[[nodiscard]] bool is_repeat_line(std::string_view body);
// `was` was such a line, and `now` is the result it pointed at, put into its place.
[[nodiscard]] bool says_it_again(std::string_view was, std::string_view now);

// The same tool with the same arguments, whatever their order.
[[nodiscard]] bool same_call(const provider::ToolCall& a, const provider::ToolCall& b);

// A result that a line in the messages from `from` up to `to` points at: the message it is in, and
// how many bytes the line stands for.
struct Repeated {
    std::size_t at = 0;
    std::size_t bytes = 0;
};

[[nodiscard]] std::vector<Repeated>
repeated_in(const provider::Messages& history, std::size_t from, std::size_t to);

// Before the messages in front of `tail` go: each line from `tail` on that points at one of them
// gets the result itself back, the last step's always, older ones while `room` bytes last. What
// does not fit, came in a batch, or may be either of two results, says that it is gone.
void bring_repeats_along(provider::Messages& history, std::size_t tail, std::size_t room);

} // namespace lol::agent
