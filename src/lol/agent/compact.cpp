#include "lol/agent/compact.hpp"

#include "lol/agent/batch.hpp"
#include "lol/agent/commands.hpp"
#include "lol/agent/failover.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/redact.hpp"
#include "lol/agent/repeat.hpp"
#include "lol/config/scrub.hpp"
#include "lol/provider/quirks.hpp"
#include "lol/tools/todo_list.hpp"

#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <deque>
#include <format>
#include <iterator>
#include <map>
#include <memory_resource>
#include <ranges>
#include <set>
#include <unordered_map>
#include <utility>

namespace lol::agent {

namespace {

std::int64_t bytes_to_tokens(std::size_t bytes) {
    return static_cast<std::int64_t>(bytes / 4);
}

// A usage reading counts the whole request it answered; after a history rewrite it overstates.
void forget_usage(provider::Messages& messages, std::size_t from, std::size_t to) {
    for (auto i = from; i < to; ++i) {
        if (messages[i].usage != provider::Usage{}) {
            messages.edit(i).usage = {};
        }
    }
}

// A message a request or a kept tail may start at without splitting a call from its result.
bool tail_boundary(const provider::Message& m) {
    return m.role == provider::Role::assistant ||
           (m.role == provider::Role::user && !is_tool_result_turn(m));
}

// Index of the newest assistant message with a usage reading; messages.size() = none.
std::size_t last_reading(const provider::Messages& messages) {
    for (std::size_t i = messages.size(); i-- > 0;) {
        const auto& u = messages[i].usage;
        if (messages[i].role == provider::Role::assistant &&
            u.in + u.cache_read + u.cache_write + u.out > 0) {
            return i;
        }
    }
    return messages.size();
}

// After a rewrite that took `saved` bytes out of the messages before `reading` (last_reading of
// the history before it): the provider's count stays the base, the bytes are only the delta.
// Every older reading is dropped; the last one keeps its output and counts the rest as `in`.
void discount_usage(provider::Messages& messages, std::size_t reading, std::size_t saved) {
    forget_usage(messages, 0, std::min(reading, messages.size()));
    if (reading >= messages.size()) {
        return;
    }
    auto& u = messages.edit(reading).usage;
    const auto input = u.in + u.cache_read + u.cache_write;
    u = provider::Usage{.in = std::max<std::int64_t>(input - bytes_to_tokens(saved), 0),
                        .out = u.out,
                        .cache_read = 0,
                        .cache_write = 0};
}

std::int64_t bytes_tokens(const provider::Messages& messages) {
    std::size_t bytes = 0;
    for (const auto& m : messages) {
        bytes += wire_bytes(m);
    }
    return bytes_to_tokens(bytes);
}

provider::Messages without_keys(provider::Messages messages, const config::Scrubber* known) {
    const Scrub scrub = [known](std::string_view text) { return config::scrubbed(text, known); };
    for (std::size_t i = 0; i < messages.size(); ++i) {
        if (auto clean = scrub_message(messages[i], scrub); clean != messages[i]) {
            messages.edit(i) = std::move(clean);
        }
    }
    return messages;
}

// Cuts a message's text and tool output to about `budget` tokens, keeping each part's head.
void cut_to(provider::Message& m, std::int64_t budget) {
    auto left = static_cast<std::size_t>(std::max<std::int64_t>(budget, 0)) * 4;
    auto cut = [&left](std::string& text) {
        if (text.size() > left) {
            text.resize(utf8_prefix(text, left).size());
            text += "\n[… cut to fit the compact model's input]";
        }
        left -= std::min(left, text.size());
    };
    for (auto& part : m.parts) {
        if (auto* t = std::get_if<provider::Text>(&part)) {
            cut(t->text);
        } else if (auto* r = std::get_if<provider::ToolResult>(&part)) {
            cut(r->content);
        }
    }
}

// Every message as text, for a part sent out of its context (no tool call without its result).
std::string flat_text(const provider::Message& m) {
    std::string out;
    for (const auto& part : m.parts) {
        if (const auto* t = std::get_if<provider::Text>(&part)) {
            out += t->text;
        } else if (const auto* c = std::get_if<provider::ToolCall>(&part)) {
            out += std::format("[call {} {}]", c->name, boost::json::serialize(c->args));
        } else if (const auto* r = std::get_if<provider::ToolResult>(&part)) {
            out += r->content;
        } else {
            continue;
        }
        out += '\n';
    }
    return out;
}

// A user message in front of `msgs`: the text is folded into the first one when that is a user
// message, since two user turns in a row are not allowed everywhere.
void lead_with(provider::Messages& msgs, std::string text) {
    if (!msgs.empty() && msgs.front().role == provider::Role::user &&
        !is_tool_result_turn(msgs.front())) {
        auto& parts = msgs.edit(0).parts;
        parts.insert(parts.begin(), provider::Part{provider::Text{std::move(text) + "\n\n"}});
        return;
    }
    msgs.insert(msgs.begin(), user_message(std::move(text)));
}

// What fits `budget` tokens of `msgs` (history only, no compact prompt): message 0, the summary of
// the compactions before, always; then the newest part that fits, starting at a boundary, with a
// note saying how much of the middle was left out. When not even the last message fits, it is cut
// down rather than sent whole.
provider::Messages fit_input(provider::Messages msgs, std::int64_t budget) {
    if (budget <= 0 || msgs.empty() || bytes_tokens(msgs) <= budget) {
        return msgs;
    }
    constexpr std::int64_t kNoteTokens = 64;
    auto room = std::max<std::int64_t>(budget - kNoteTokens, 0);
    // The first message, as text, at most a third of the room: the summary that came before.
    std::string first;
    if (msgs.size() > 1) {
        first = flat_text(msgs.front());
        const auto share = static_cast<std::size_t>(room / 3) * 4;
        if (first.size() > share) {
            first = std::string(utf8_prefix(first, share)) +
                    "\n[… cut to fit the compact model's input]";
        }
        room -= bytes_to_tokens(first.size());
    }
    std::optional<std::size_t> start;
    std::int64_t used = 0;
    for (std::size_t i = msgs.size(); i-- > 1;) {
        used += bytes_to_tokens(wire_bytes(msgs[i]));
        if (used > room) {
            break;
        }
        if (tail_boundary(msgs[i])) {
            start = i;
        }
    }
    if (!start) {
        start = msgs.size() - 1;
        if (msgs.back().role == provider::Role::tool || is_tool_result_turn(msgs.back())) {
            // Its call is left out: a bare tool result is invalid input, so send it as text.
            std::string text = "Output of the latest tool call (the call itself is left out):\n";
            for (const auto& part : msgs.back().parts) {
                if (const auto* r = std::get_if<provider::ToolResult>(&part)) {
                    text += r->content;
                    text += '\n';
                }
            }
            msgs.edit(*start) = user_message(std::move(text));
        }
        cut_to(msgs.edit(*start), room);
    }
    provider::Messages out;
    out.append(msgs.begin() + static_cast<std::ptrdiff_t>(*start), msgs.end());
    const auto left_out = *start - (first.empty() ? 0 : 1);
    std::string note =
        first.empty()
            ? std::format("[{} earlier messages are left out: they do not fit the compact model's "
                          "input. Summarise what follows; the goal and done-when are pinned "
                          "separately.]",
                          left_out)
            : std::format("[The session's first message follows, then {} earlier messages are "
                          "left out: they do not fit the compact model's input. Summarise all "
                          "that is shown; the goal and done-when are pinned separately.]\n\n{}",
                          left_out,
                          first);
    lead_with(out, std::move(note));
    return out;
}

// Consecutive parts of `msgs`, each at most `room` tokens where a part can be, cut only where a
// request may start (a tool call stays with its result). A single exchange larger than `room`
// is a part of its own, cut later by fit_input.
std::vector<provider::Messages> split_parts(const provider::Messages& msgs, std::int64_t room) {
    std::vector<provider::Messages> parts;
    auto unit = msgs.begin(); // where the open one starts
    std::int64_t unit_tokens = 0;
    std::int64_t part_tokens = 0;
    auto close_unit = [&](provider::Messages::const_iterator end) {
        if (unit == end) {
            return;
        }
        if (parts.empty() || part_tokens + unit_tokens > room) {
            parts.emplace_back();
            part_tokens = 0;
        }
        parts.back().append(unit, end);
        part_tokens += unit_tokens;
        unit = end;
        unit_tokens = 0;
    };
    for (auto m = msgs.begin(); m != msgs.end(); ++m) {
        if (tail_boundary(*m)) {
            close_unit(m);
        }
        unit_tokens += bytes_to_tokens(wire_bytes(*m));
    }
    close_unit(msgs.end());
    return parts;
}

// summary + pins first, then the kept tail from `tail` on (usage readings dropped), never ending
// on the assistant. `keep`: the tokens the tail may take, with what it points at.
void rebuild(provider::Messages& history, std::string head, std::size_t tail, std::int64_t keep) {
    std::int64_t taken = 0;
    for (auto i = tail; i < history.size(); ++i) {
        taken += bytes_to_tokens(wire_bytes(history[i]));
    }
    bring_repeats_along(
        history, tail, static_cast<std::size_t>(std::max<std::int64_t>(keep - taken, 0)) * 4);
    provider::Messages next;
    next.push_back(user_message(std::move(head)));
    if (tail == history.size() || history[tail].role != provider::Role::assistant) {
        provider::Message ack;
        ack.role = provider::Role::assistant;
        ack.parts.emplace_back(provider::Text{"Understood; continuing from the summary."});
        next.push_back(std::move(ack));
    }
    const auto kept = next.size();
    next.append(history.begin() + static_cast<std::ptrdiff_t>(tail), history.end());
    forget_usage(next, kept, next.size());
    strip_thinking_from(next, 0); // signed behind the history the summary replaced
    if (next.back().role == provider::Role::assistant) {
        next.push_back(user_message("Continue from the summary."));
    }
    history = std::move(next);
}

// `path` of a read/edit/write call, as written (`file_path` is how some models name it).
std::string path_of(const provider::ToolCall& call) {
    auto path = string_arg(call, "path");
    return path.empty() ? string_arg(call, "file_path") : path;
}

} // namespace

std::expected<CompactPolicy, std::string> CompactPolicy::parse(std::string_view arg) {
    if (arg == "auto") {
        return CompactPolicy{};
    }
    if (arg == "off") {
        return CompactPolicy{Mode::off, 0};
    }
    if (arg.ends_with('%')) {
        arg.remove_suffix(1);
    }
    int pct = 0;
    auto [end, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), pct);
    if (ec != std::errc{} || end != arg.data() + arg.size() || pct < 1 || pct > 100) {
        return std::unexpected(
            std::format("/autocompact takes a percentage 1-100, auto or off; got \"{}\"", arg));
    }
    return CompactPolicy{Mode::percent, pct};
}

std::string CompactPolicy::str() const {
    switch (mode) {
    case Mode::automatic:
        return "auto";
    case Mode::off:
        return "off";
    case Mode::percent:
        return std::format("{}%", percent);
    }
    return "auto";
}

std::optional<std::int64_t> compact_threshold(const CompactPolicy& policy,
                                              std::int64_t window,
                                              std::int64_t max_output,
                                              std::int64_t dear_from) {
    // The next request plus its output plus a 5 % margin would not fit.
    const auto full = window - max_output - window * 5 / 100;
    switch (policy.mode) {
    case CompactPolicy::Mode::off:
        return std::nullopt;
    case CompactPolicy::Mode::percent:
        return std::min(window * policy.percent / 100, full);
    case CompactPolicy::Mode::automatic:
        break;
    }
    const auto at = window > kBigWindow
                        ? static_cast<std::int64_t>(static_cast<double>(window) * kBigWindowRatio)
                        : full;
    return dear_from > 0 ? std::min(at, dear_from * (100 - kBeforeDearPercent) / 100) : at;
}

bool has_reading(const provider::Messages& history) {
    return last_reading(history) < history.size();
}

std::chrono::minutes cache_life(const provider::Messages& history) {
    const auto at = last_reading(history);
    return at < history.size() ? provider::cache_life(history[at].model, history[at].usage)
                               : std::chrono::minutes{5};
}

double token_density(const provider::Messages& history, std::int64_t prefix) {
    const auto at = last_reading(history);
    if (at >= history.size()) {
        return 1;
    }
    const auto& u = history[at].usage;
    std::size_t bytes = 0;
    for (std::size_t i = 0; i < at; ++i) {
        bytes += wire_bytes(history[i]);
    }
    const auto counted = static_cast<double>(u.in + u.cache_read + u.cache_write);
    const auto estimated = static_cast<double>(prefix + bytes_to_tokens(bytes));
    return std::clamp(counted / std::max(estimated, 1.0), 1.0, 3.0);
}

std::int64_t estimate_tokens(const provider::Messages& history) {
    std::int64_t base = 0;
    std::size_t from = 0;
    if (const auto at = last_reading(history); at < history.size()) {
        const auto& u = history[at].usage;
        base = u.in + u.cache_read + u.cache_write + u.out;
        from = at + 1;
    }
    std::size_t bytes = 0;
    for (auto i = from; i < history.size(); ++i) {
        bytes += wire_bytes(history[i]);
    }
    return base + bytes_to_tokens(bytes);
}

namespace {

constexpr std::string_view kElidedHead = "[elided: ";

// Does a line that stays point at this result of message `at`?
bool points_at(const std::vector<Repeated>& lines, std::size_t at, std::string_view content) {
    return std::ranges::any_of(
        lines, [&](const auto& line) { return line.at == at && line.bytes <= content.size(); });
}

// A stub for an elided result, with what lasts of it.
std::string stub_for(std::string stub, std::string_view was) {
    if (auto lasts = lasting_in(was); !lasts.empty()) {
        stub += '\n';
        stub += lasts;
    }
    return stub;
}

} // namespace

std::size_t elide_old_tool_output(provider::Messages& history,
                                  std::size_t keep_turns,
                                  const config::Scrubber* known) {
    // Find the index where the last `keep_turns` assistant turns begin.
    std::size_t turns = 0;
    std::size_t cutoff = 0;
    for (std::size_t i = history.size(); i-- > 0;) {
        if (history[i].role == provider::Role::assistant && ++turns == keep_turns) {
            cutoff = i;
            break;
        }
    }
    if (turns < keep_turns) {
        return 0;
    }
    std::map<std::string, std::string, std::less<>> names; // call id → tool name
    std::size_t elided = 0;
    auto first = history.size(); // the first message rewritten
    const auto reading = last_reading(history);
    std::size_t saved = 0; // bytes taken out before the reading
    auto held = repeated_in(history, cutoff, history.size());
    for (auto i = cutoff; i-- > 0;) { // what stays for a line holds what its own lines point at
        if (std::ranges::any_of(history[i].parts, [&](const auto& part) {
                const auto* r = std::get_if<provider::ToolResult>(&part);
                return r != nullptr && points_at(held, i, r->content);
            })) {
            std::ranges::move(repeated_in(history, i, i + 1), std::back_inserter(held));
        }
    }
    for (std::size_t i = 0; i < cutoff; ++i) {
        const auto goes = [&](const provider::Part& part) {
            const auto* r = std::get_if<provider::ToolResult>(&part);
            return r != nullptr && !r->content.starts_with(kElidedHead) &&
                   !points_at(held, i, r->content);
        };
        for (const auto* c : tool_calls_of(history[i])) {
            names[c->id] = c->name;
        }
        if (std::ranges::none_of(history[i].parts, goes)) {
            continue;
        }
        for (auto& part : history.edit(i).parts) {
            if (goes(part)) {
                auto* r = std::get_if<provider::ToolResult>(&part);
                auto it = names.find(r->call_id);
                auto tool = it == names.end() ? std::string("tool") : it->second;
                const auto clean = config::scrubbed(r->content, known);
                // A line that says "still there" goes no later than what it points at.
                const auto was = is_repeat_line(r->content) ? std::string_view("the same as before")
                                                            : first_line(clean);
                auto stub = stub_for(std::format("{}{} {}]", kElidedHead, tool, was), r->content);
                if (i < reading && stub.size() < r->content.size()) {
                    saved += r->content.size() - stub.size();
                }
                r->content = std::move(stub);
                ++elided;
                first = std::min(first, i);
            }
        }
    }
    if (elided > 0) {
        strip_thinking_from(history, first);
        discount_usage(history, reading, saved);
    }
    return elided;
}

bool leave_out_last_output(provider::Messages& history, std::string_view why) {
    const auto result = [](const provider::Part& part) {
        return std::holds_alternative<provider::ToolResult>(part);
    };
    if (history.empty() || std::ranges::none_of(history.back().parts, result)) {
        return false;
    }
    auto& last = history.edit(history.size() - 1);
    (void)drop_images(last, "");
    auto note = std::format("[output left out: {}. The call ran, and what it did stands. Do not "
                            "read the same text again: take another source or a part of it, or go "
                            "on without it.]",
                            why);
    for (auto& part : last.parts) {
        if (auto* r = std::get_if<provider::ToolResult>(&part)) {
            const auto lasts = lasting_in(r->content, false);
            r->content = std::exchange(note, "[left out too]");
            if (!lasts.empty()) {
                r->content += "\n" + lasts;
            }
        }
    }
    return true;
}

namespace {

bool same_word(std::string_view a, std::string_view b) {
    return std::ranges::equal(
        a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

// Without the last reply and what came after it, where a tail from `tail` on keeps them.
void leave_out_last_exchange(provider::Messages& history, std::size_t tail) {
    auto at = history.size();
    while (at > 0 && history[at - 1].role != provider::Role::assistant) {
        --at;
    }
    if (at > 1 && tail < at) {
        history.erase(history.begin() + static_cast<std::ptrdiff_t>(at - 1), history.end());
    }
}

// A summary request that carries the agent's tools (for the cached prefix) still wants text.
constexpr std::string_view kNoTools = "\n\nAnswer with the summary as text; do not call a tool.";
constexpr std::string_view kSupersededHead = "[superseded: a later read of ";
constexpr std::string_view kSupersededTail = " shows it]";
constexpr std::string_view kDroppedHead = "[dropped: ";
constexpr std::string_view kDroppedTail = " was edited after this read; read it again if needed]";

// Did the words of a file go with this result, which stands no longer as it was? Those of a stub
// had gone before. What an edit or a write that went through had to say of it is in its arguments;
// one that was refused brought the text in its result.
bool held_words(const provider::ToolCall* call, const provider::ToolResult& result) {
    const auto is_stub = [&result](std::string_view head) {
        return result.content.starts_with(head);
    };
    const bool changed = call != nullptr && !result.is_error &&
                         (same_word(call->name, "edit") || same_word(call->name, "write"));
    return !changed &&
           std::ranges::none_of(std::array{kElidedHead, kSupersededHead, kDroppedHead}, is_stub);
}

} // namespace

std::vector<std::string> calls_gone(const provider::Messages& was, const provider::Messages& now) {
    // An id that a provider used twice counts as gone when either of its calls is.
    std::multimap<std::string_view, const provider::ToolCall*> calls;
    std::multimap<std::string_view, std::string_view> results;
    std::set<const provider::Message*> both; // shared by the two: nothing of it went
    for (const auto& message : now) {
        both.insert(&message);
        for (const auto& part : message.parts) {
            if (const auto* call = std::get_if<provider::ToolCall>(&part)) {
                calls.emplace(call->id, call);
            } else if (const auto* result = std::get_if<provider::ToolResult>(&part)) {
                results.emplace(result->call_id, result->content);
            }
        }
    }
    const auto among = [](const auto& all, std::string_view id, auto&& same) {
        const auto [from, to] = all.equal_range(id);
        return std::any_of(from, to, [&](const auto& entry) { return same(entry.second); });
    };
    std::set<std::string> gone;
    // With what `call` carried, which a later call of that id did not.
    const auto goes = [&gone](std::string_view id, const provider::ToolCall* call) {
        gone.emplace(id);
        if (call == nullptr || !is_batch(call->name)) {
            return;
        }
        if (auto opened = open_batch(*call)) {
            for (auto& inner : *opened) {
                gone.insert(std::move(inner.id));
            }
        }
    };
    std::map<std::string_view, const provider::ToolCall*> asked; // of `was`, as far as it was read
    for (const auto& message : was) {
        for (const auto& part : message.parts) {
            if (const auto* call = std::get_if<provider::ToolCall>(&part)) {
                asked.insert_or_assign(call->id, call);
                if (!both.contains(&message) && !among(calls, call->id, [&](const auto* other) {
                        return same_call(*call, *other);
                    })) {
                    goes(call->id, call);
                }
            } else if (const auto* result = std::get_if<provider::ToolResult>(&part);
                       result != nullptr && !both.contains(&message)) {
                const auto at = asked.find(result->call_id);
                const auto* const answered = at == asked.end() ? nullptr : at->second;
                if (held_words(answered, *result) &&
                    !among(results, result->call_id, [&](std::string_view text) {
                        return text == result->content || says_it_again(result->content, text);
                    })) {
                    goes(result->call_id, answered);
                }
            }
        }
    }
    return {gone.begin(), gone.end()};
}

std::int64_t elide_superseded_reads(provider::Messages& history,
                                    std::int64_t min_tokens,
                                    std::pmr::memory_resource& arena) {
    enum class Kind : std::uint8_t { read, change };

    struct Call {
        Kind kind;
        std::pmr::string path; // lexically normal
        std::pmr::string key;  // path + the args: the same range of the same file
    };

    struct Read {
        const Call* call;
        std::size_t at;   // message index
        std::size_t part; // in it
    };

    // Only reads and changes are kept; every other call costs nothing. A deque never moves what
    // it holds, so the views below stay valid; an id a provider reused points at its newest call.
    std::pmr::deque<Call> seen(&arena);
    std::pmr::unordered_map<std::string_view, const Call*> calls(&arena);
    std::pmr::vector<Read> reads(&arena);
    std::pmr::unordered_map<std::string_view, std::size_t> last_read(&arena);   // key → read no.
    std::pmr::unordered_map<std::string_view, std::size_t> last_change(&arena); // path → at
    for (std::size_t i = 0; i < history.size(); ++i) {
        const auto& parts = history[i].parts;
        for (std::size_t p = 0; p < parts.size(); ++p) {
            if (const auto* c = std::get_if<provider::ToolCall>(&parts[p])) {
                const bool read = same_word(c->name, "read");
                auto path = read || same_word(c->name, "edit") || same_word(c->name, "write")
                                ? path_of(*c)
                                : std::string{};
                if (path.empty()) {
                    calls.erase(c->id); // its result is not an earlier read's of the same id
                    continue;
                }
                Call call{read ? Kind::read : Kind::change,
                          std::pmr::string(std::filesystem::path(path).lexically_normal().native(),
                                           &arena),
                          std::pmr::string(&arena)};
                if (read) {
                    call.key = call.path;
                    call.key += '\x1f';
                    call.key += boost::json::serialize(c->args);
                }
                calls.insert_or_assign(c->id, &seen.emplace_back(std::move(call)));
            } else if (const auto* r = std::get_if<provider::ToolResult>(&parts[p])) {
                const auto it = calls.find(r->call_id);
                if (it == calls.end() || r->is_error || is_repeat_line(r->content)) {
                    continue; // a line that points at an earlier read supersedes nothing
                }
                const auto& call = *it->second;
                if (call.kind == Kind::read) {
                    last_read[call.key] = reads.size();
                    reads.push_back(Read{.call = &call, .at = i, .part = p});
                } else {
                    last_change[call.path] = i;
                }
            }
        }
    }
    const auto content_of = [](const provider::Message& m, const Read& read) -> const std::string& {
        return std::get<provider::ToolResult>(m.parts[read.part]).content;
    };
    const auto held = repeated_in(history, 0, history.size());
    // Measured first, formatted only when the batch is worth it.
    std::size_t saved = 0;
    std::pmr::vector<std::pair<std::size_t, bool>> changes(&arena); // read no., dropped (vs stub)
    for (std::size_t k = 0; k < reads.size(); ++k) {
        const auto& read = reads[k];
        const auto& content = content_of(history[read.at], read);
        if (content.starts_with(kSupersededHead) || content.starts_with(kDroppedHead) ||
            points_at(held, read.at, content)) {
            continue;
        }
        const auto w = last_change.find(read.call->path);
        const bool dropped = w != last_change.end() && w->second > read.at;
        if (!dropped && last_read.at(read.call->key) == k) {
            continue;
        }
        const auto stub =
            read.call->path.size() + (dropped ? kDroppedHead.size() + kDroppedTail.size()
                                              : kSupersededHead.size() + kSupersededTail.size());
        if (stub < content.size()) {
            saved += content.size() - stub;
            changes.emplace_back(k, dropped);
        }
    }
    const auto tokens = bytes_to_tokens(saved);
    if (changes.empty() || tokens < min_tokens) {
        return 0;
    }
    auto first = history.size();
    const auto reading = last_reading(history);
    std::size_t counted = 0;              // of `saved`, what the reading counted
    provider::Message* message = nullptr; // our copy of the one at `copied`
    auto copied = history.size();
    for (const auto& [k, dropped] : changes) {
        first = std::min(first, reads[k].at);
        const auto& path = reads[k].call->path;
        if (reads[k].at != copied) { // the reads are in order, so a message is copied once
            copied = reads[k].at;
            message = &history.edit(copied);
        }
        auto& content = std::get<provider::ToolResult>(message->parts[reads[k].part]).content;
        auto stub =
            stub_for(dropped ? std::format("{}{}{}", kDroppedHead, path, kDroppedTail)
                             : std::format("{}{}{}", kSupersededHead, path, kSupersededTail),
                     content);
        if (reads[k].at < reading && stub.size() < content.size()) {
            counted += content.size() - stub.size();
        }
        content = std::move(stub);
    }
    strip_thinking_from(history, first);
    discount_usage(history, reading, counted);
    return tokens;
}

void pin_without_summary(provider::Messages& history,
                         const Pins& pins,
                         std::int64_t keep,
                         std::string_view why,
                         std::string_view kept_in) {
    const auto tail = verbatim_tail_start(history, keep);
    std::string head = std::format(
        "Compacted without a summary ({}): the earlier messages are {}. What is pinned below, "
        "the plan's status.yml and `git log` say where the work stands: read them before the next "
        "step.",
        why,
        kept_in.empty()
            ? "gone"
            : std::format("word for word in {}: grep it before you do work again", kept_in));
    if (!pins.empty()) {
        head += "\n\n" + pins.render();
    }
    rebuild(history, std::move(head), tail, keep);
}

namespace {

// The first `count` messages of `whole`, or of `history` without one: an elision changes messages,
// never their number. Shared, not copied.
provider::Messages
first_of(const provider::Messages& history, const provider::Messages& whole, std::size_t count) {
    const auto& from = whole.size() == history.size() ? whole : history;
    provider::Messages out;
    out.append(from.begin(), from.begin() + static_cast<std::ptrdiff_t>(count));
    return out;
}

constexpr std::string_view kUserLinesHead =
    "The user added while it ran (the newest last; these win over the goal where they differ):\n";
constexpr std::string_view kThenTypedHead =
    "The user typed after it, while you worked on it (the newest last; these win where they "
    "differ):\n";

std::string user_lines_block(const std::vector<std::string>& lines,
                             std::string_view head = kUserLinesHead) {
    if (lines.empty()) {
        return {};
    }
    std::string out(head);
    for (const auto& line : lines) {
        out += "- ";
        for (const char c : line) { // a pasted block stays one item
            out += c;
            out += c == '\n' ? "  " : "";
        }
        out += '\n';
    }
    return out;
}

} // namespace

std::string Pins::goal_with_user_lines() const {
    if (user_lines.empty()) {
        return goal;
    }
    return std::format("{}\n\n{}", goal, user_lines_block(user_lines));
}

std::string lasting_in(std::string_view text, bool was_read) {
    constexpr std::string_view kOpen = "<lol-reminder>";
    constexpr std::string_view kClose = "</lol-reminder>";
    constexpr std::string_view kFromUser = "\u2709 from user: ";
    std::string out;
    for (auto at = text.find(kOpen); at != std::string_view::npos; at = text.find(kOpen, at)) {
        const auto end = text.find(kClose, at);
        const auto stop = end == std::string_view::npos ? text.size() : end + kClose.size();
        const auto block = text.substr(at, stop - at);
        const auto said = block.substr(kOpen.size());
        if (!was_read || said.starts_with(kFromUser) || said.starts_with(kPathRules)) {
            out += (out.empty() ? "" : "\n");
            out += block;
            at = stop;
        } else {
            at += kOpen.size(); // it may be a file's own text that nothing closes
        }
    }
    return out;
}

std::string Pins::render() const {
    std::string out;
    if (!rules.empty()) {
        out += std::format("{}\n\n", rules);
    }
    if (!message.empty()) {
        out += std::format("The user's last message, word for word:\n{}\n", message);
    }
    out += user_lines_block(user_lines, message.empty() ? kUserLinesHead : kThenTypedHead);
    if (!goal.empty()) {
        out += std::format("Goal (still in force after compaction):\n{}\n", goal);
    }
    if (!decisions.empty()) {
        out += "Decisions the user gave (their answers to `ask`; they hold):\n";
        for (const auto& d : decisions) {
            out += std::format("- {}\n", d);
        }
    }
    if (!done_when.empty()) {
        out += "Done-when:\n";
        for (const auto& item : done_when) {
            out += std::format("- {}\n", item);
        }
    }
    if (!gaps.empty()) {
        out += "The judge's last gaps:\n";
        for (const auto& gap : gaps) {
            out += std::format("- {}\n", gap);
        }
    }
    if (!plan_dir.empty()) {
        out += std::format("Plan: {}/ is the memory of this run: read it again (overview.md, "
                           "status.yml) before the next slice; where this summary and the plan "
                           "disagree, the plan is right.\n",
                           plan_dir);
        if (!plan_status.empty()) {
            out += std::format("Its status.yml now:\n{}\n", plan_status);
        }
    }
    if (!checks.empty()) {
        out += "The run's checks, as lol saw them end (a green one is no proof of what changed "
               "after it):\n";
        for (const auto& line : checks) {
            out += std::format("- {}\n", line);
        }
    }
    if (!done.empty()) {
        out += "What is done (git diff since the run started):\n" + done;
    }
    if (!ledger.empty()) {
        out += "The run's PRs:\n";
        for (const auto& line : ledger) {
            out += std::format("- {}\n", line);
        }
    }
    if (!todo.empty()) {
        out += "Todo list, as it stands:\n" + tools::render_todo(todo);
    }
    out += brief;
    return out;
}

std::int64_t last_exchange_tokens(const provider::Messages& history) {
    std::int64_t sum = 0;
    for (const auto& message : std::views::reverse(history)) {
        sum += bytes_to_tokens(wire_bytes(message));
        if (message.role == provider::Role::assistant) {
            break;
        }
    }
    return sum;
}

std::size_t verbatim_tail_start(const provider::Messages& history, std::int64_t budget) {
    std::int64_t used = 0;
    std::size_t start = history.size();
    for (std::size_t i = history.size(); i-- > 0;) {
        used += bytes_to_tokens(wire_bytes(history[i]));
        if (used > budget) {
            break;
        }
        if (tail_boundary(history[i])) {
            start = i;
        }
    }
    return start;
}

boost::asio::awaitable<std::expected<std::string, Failure>> Compactor::ask(
    provider::Request req, const std::vector<std::string>& models, const OnSwitch& on_switch) {
    const auto wanted = req.max_tokens;
    for (int attempt = 0;; ++attempt) {
        req.max_tokens = wanted;
        provider::NullSink sink; // the summary goes into the history: nobody watches it type
        auto reply = co_await stream_through(provider_, req, sink, models, nullptr, on_switch);
        if (!reply) {
            co_return std::unexpected(failure_of(reply.error(), "compaction failed: "));
        }
        if (reply->stop == provider::StopReason::max_tokens && attempt == 0) {
            // Once, shorter: the plan and git keep the detail a summary need not repeat. And
            // without thinking, which may be what took the room.
            req.reasoning = provider::Reasoning::off;
            req.reasoning_chosen = true;
            req.messages.edit(req.messages.size() - 1)
                .parts.emplace_back(provider::Text{std::format(
                    "\n\nA summary written for this was cut at the output limit. Write it again, "
                    "each section at most {} lines: the plan's status.yml and `git log` hold the "
                    "rest, so point to them instead of repeating them.",
                    kConciseSectionLines)});
            continue;
        }
        if (reply->stop == provider::StopReason::max_tokens ||
            reply->stop == provider::StopReason::error) {
            // An incomplete or failed summary never replaces the history it was to stand for.
            co_return std::unexpected(
                Failure{.message = std::format("compaction failed: the compact model's reply {}",
                                               reply->stop == provider::StopReason::error
                                                   ? "ended with an error"
                                                   : "was cut at its output limit twice"),
                        .cause = cause_of(reply->stop)});
        }
        auto summary = provider::text_of(*reply);
        if (summary.empty()) {
            co_return std::unexpected(
                Failure{.message = "compaction failed: the compact model returned no text"});
        }
        co_return summary;
    }
}

boost::asio::awaitable<std::expected<void, Failure>> Compactor::summarise(
    provider::Messages& history, std::string_view system, const Pins& pins, std::int64_t keep) {
    provider::Request like;
    like.system = std::string(system);
    co_return co_await summarise(history, like, pins, keep);
}

boost::asio::awaitable<std::expected<void, Failure>>
Compactor::summarise(provider::Messages& history,
                     const provider::Request& like,
                     const Pins& pins,
                     std::int64_t keep,
                     OnSwitch on_switch,
                     provider::Messages as_sent,
                     provider::Messages whole) {
    const auto tail = verbatim_tail_start(history, keep);
    // The summary request: the history (the cached prefix), then the compact prompt last. Past the
    // compact model's input, one request per part that fits, then one that merges their summaries.
    provider::Request req = like;
    req.messages.clear();
    const auto models = model_();
    req.model = models.empty() ? std::string{} : models.front();
    // `like` may ask for less: in a small window the summary has to leave room for the work.
    req.max_tokens = std::min(provider::Request{}.max_tokens, like.max_tokens);
    if (req.model != like.model) {
        // Another model reads nothing cached: its tools and thinking would only cost.
        req.tools.clear();
        req.reasoning = provider::Reasoning::off;
        req.reasoning_chosen = false;
        req.cache = false;
    }
    auto fixed = prompt_.size() + kNoTools.size() + req.system.size() + req.system_tail.size();
    for (const auto& t : req.tools) {
        fixed += t.name.size() + t.description.size() + boost::json::serialize(t.schema).size();
    }
    const auto reserved = bytes_to_tokens(fixed) + 16;
    auto budget = input_budget_;
    bool sees = false; // pictures go only to a model known to take them: a refusal ends the run
    if (budget == 0) {
        const auto limits = co_await provider_.limits(req.model);
        sees = limits.images == true;
        if (limits.window > 0) {
            // A tenth spare: sizes are estimated from bytes, and this request must not overflow.
            budget = std::max<std::int64_t>(
                limits.window * 9 / 10 - reply_room(limits, req.max_tokens), reserved + 1);
        }
    }
    // As the last request sent it, which fit: neither cut nor split, or none of it is read from the
    // cache. What came since is not in there yet, and it stays word for word: without it the
    // summary is as cheap as can be, and below a price step like that request.
    const bool cached = !as_sent.empty() && req.model == like.model;
    if (cached) {
        leave_out_last_exchange(as_sent, tail);
    }
    const auto room = cached || budget <= 0 ? 0 : std::max<std::int64_t>(budget - reserved, 1);
    // What the compact model reads. That one has not seen the tools' output, and may be another
    // provider's: it gets no key, and what is cut to fit has none to be cut through.
    auto shown =
        cached ? std::move(as_sent) : without_keys(history, scrubber_ ? scrubber_() : nullptr);
    auto request = [&](provider::Messages msgs, std::string_view prompt) {
        msgs = fit_input(std::move(msgs), room);
        if (!sees && !cached) { // that model has taken them, and they are in what it has cached
            (void)drop_images(msgs, "[image left out of what is summarised]");
        }
        // The agent's tools ride along for the cache: the answer is text all the same.
        const auto asked =
            req.tools.empty() ? std::string(prompt) : std::format("{}{}", prompt, kNoTools);
        if (!msgs.empty() && msgs.back().role == provider::Role::user) {
            msgs.edit(msgs.size() - 1)
                .parts.emplace_back(provider::Text{std::format("\n\n{}", asked)});
        } else {
            msgs.push_back(user_message(asked));
        }
        auto r = req;
        r.messages = std::move(msgs);
        return r;
    };
    const auto part_header = [](std::size_t i, std::size_t n) {
        return std::format("[Part {} of {} of the session, oldest first: the other parts are "
                           "summarised separately.]",
                           i,
                           n);
    };
    const auto part_prompt = [this](std::size_t i, std::size_t n) {
        return std::format(
            "{}\n\nThis is part {} of {}: summarise only what it shows.", prompt_, i, n);
    };
    // A part also carries its header and a prompt longer than `reserved` counted: packed to
    // `room` less those, it is never cut by fit_input once they are added.
    constexpr std::size_t kMost = 99'999;
    const auto part_extra =
        bytes_to_tokens(part_header(kMost, kMost).size() + 2 +
                        (part_prompt(kMost, kMost).size() - prompt_.size()) + 2) +
        8; // the joins, and the per-message rounding of the header
    auto parts = room > 0 && bytes_tokens(shown) > room
                     ? split_parts(shown, std::max<std::int64_t>(room - part_extra, 1))
                     : std::vector<provider::Messages>{};
    std::expected<std::string, Failure> summary;
    if (parts.size() <= 1) {
        auto all_at_once = request(std::move(shown), prompt_);
        summary = co_await ask(std::move(all_at_once), models, on_switch);
    } else {
        std::string merged;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            auto part = std::move(parts[i]);
            lead_with(part, part_header(i + 1, parts.size()));
            auto one = co_await ask(
                request(std::move(part), part_prompt(i + 1, parts.size())), models, on_switch);
            if (!one) {
                co_return std::unexpected(std::move(one.error()));
            }
            merged += std::format("# Part {} of {}\n\n{}\n\n", i + 1, parts.size(), *one);
        }
        provider::Messages msgs;
        msgs.push_back(user_message(std::format(
            "The session was too long to summarise at once. Below are the summaries of its {} "
            "parts, oldest first; where they disagree, the later part is right.\n\n{}",
            parts.size(),
            merged)));
        summary = co_await ask(
            request(
                std::move(msgs),
                std::format("{}\n\nMerge the parts' summaries into this one summary.", prompt_)),
            models,
            on_switch);
    }
    if (!summary) {
        co_return std::unexpected(std::move(summary.error()));
    }
    std::string head = "Summary of the session so far (compacted):\n\n" + *summary;
    if (keep_replaced_) {
        // Now, and not beside the summary's request: one that fails or an Esc replaces nothing.
        auto replaced = first_of(history, whole, tail);
        const auto kept_in = co_await keep_replaced_(like.agent, std::move(replaced));
        if (!kept_in.empty()) {
            head +=
                std::format("\n\nWhat this summary replaced is word for word in {}: grep it for "
                            "an error, a number or a decision before you do work again.",
                            kept_in);
        }
    }
    if (!pins.empty()) {
        head += "\n\n" + pins.render();
    }
    rebuild(history, std::move(head), tail, keep);
    co_return std::expected<void, Failure>{};
}

boost::asio::awaitable<void> Compactor::pin_without_summary(provider::Messages& history,
                                                            std::string agent,
                                                            const Pins& pins,
                                                            std::int64_t keep,
                                                            std::string why,
                                                            provider::Messages whole) {
    std::string kept_in;
    if (keep_replaced_) {
        auto replaced = first_of(history, whole, verbatim_tail_start(history, keep));
        kept_in = co_await keep_replaced_(std::move(agent), std::move(replaced));
    }
    lol::agent::pin_without_summary(history, pins, keep, why, kept_in);
}

std::string diffstat_by_dir(std::string_view numstat) {
    struct Dir {
        std::size_t files = 0;
        std::uint64_t added = 0;
        std::uint64_t removed = 0;
    };

    std::map<std::string, Dir, std::less<>> dirs;
    for (auto line : numstat | std::views::split('\n')) {
        const std::string_view l(line.begin(), line.end());
        const auto t1 = l.find('\t');
        const auto t2 = t1 == std::string_view::npos ? t1 : l.find('\t', t1 + 1);
        if (t2 == std::string_view::npos) {
            continue;
        }
        const auto number = [](std::string_view text) {
            std::uint64_t n = 0; // `-` for a binary file: no lines
            (void)std::from_chars(text.data(), text.data() + text.size(), n);
            return n;
        };
        const std::filesystem::path file(l.substr(t2 + 1));
        std::string dir;
        int depth = 0;
        for (const auto& piece : file.parent_path()) {
            if (++depth > 3) {
                break;
            }
            dir += piece.string() + "/";
        }
        auto& d = dirs[dir.empty() ? std::string("./") : dir];
        ++d.files;
        d.added += number(l.substr(0, t1));
        d.removed += number(l.substr(t1 + 1, t2 - t1 - 1));
    }
    std::vector<std::pair<std::string, Dir>> sorted(dirs.begin(), dirs.end());
    std::ranges::stable_sort(sorted, std::greater<>{}, [](const auto& kv) {
        return kv.second.added + kv.second.removed;
    });
    std::string out;
    for (std::size_t i = 0; i < sorted.size() && i < kDiffstatMaxDirs; ++i) {
        const auto& [dir, d] = sorted[i];
        out += std::format("- {}: {} file{}, +{} -{}\n",
                           dir,
                           d.files,
                           d.files == 1 ? "" : "s",
                           d.added,
                           d.removed);
    }
    if (sorted.size() > kDiffstatMaxDirs) {
        out += std::format("- … {} more directories (git diff --stat)\n",
                           sorted.size() - kDiffstatMaxDirs);
    }
    return out;
}

boost::asio::awaitable<void> RunProgress::fill(Pins& pins) {
    if (sources_.plan_dir) {
        pins.plan_dir = sources_.plan_dir();
    }
    if (!pins.plan_dir.empty()) {
        // Through the shell, like git: no disk read on the agent's strand. One byte past the cap
        // says the file goes on.
        const auto file = (std::filesystem::path(pins.plan_dir) / "status.yml").string();
        const auto status = co_await shell_.run(
            std::format("head -c {} -- {}", kPlanStatusMaxBytes + 1, shell_quote(file)), root_);
        if (status && status->exit_code == 0) {
            pins.plan_status = status->output;
            if (pins.plan_status.size() > kPlanStatusMaxBytes) {
                pins.plan_status = std::format("{}\n[… cut: read {} for the rest]",
                                               utf8_prefix(pins.plan_status, kPlanStatusMaxBytes),
                                               file);
            }
        }
    }
    const auto start = sources_.start ? sources_.start() : std::string{};
    if (!start.empty()) {
        const auto diff = co_await shell_.run(
            std::format("{} diff --numstat --no-renames {} --", kLocklessGit, shell_quote(start)),
            root_);
        if (diff && diff->exit_code == 0) {
            pins.done = diffstat_by_dir(diff->output);
        }
    }
    if (sources_.ledger != nullptr) {
        pins.ledger = sources_.ledger->lines();
    }
    if (sources_.checks) {
        pins.checks = co_await sources_.checks();
    }
}

} // namespace lol::agent
