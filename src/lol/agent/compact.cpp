#include "lol/agent/compact.hpp"

#include "lol/agent/history.hpp"
#include "lol/tools/todo_list.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <map>
#include <ranges>

namespace lol::agent {

namespace {

std::int64_t bytes_to_tokens(std::size_t bytes) {
    return static_cast<std::int64_t>(bytes / 4);
}

// A usage reading counts the whole request it answered; after a history rewrite it overstates.
void forget_usage(std::span<provider::Message> messages) {
    for (auto& m : messages) {
        m.usage = {};
    }
}

// A message a request or a kept tail may start at without splitting a call from its result.
bool tail_boundary(const provider::Message& m) {
    return m.role == provider::Role::assistant ||
           (m.role == provider::Role::user && !is_tool_result_turn(m));
}

std::int64_t bytes_tokens(std::span<const provider::Message> messages) {
    std::size_t bytes = 0;
    for (const auto& m : messages) {
        bytes += wire_bytes(m);
    }
    return bytes_to_tokens(bytes);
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

// The newest part of `msgs` (history only, no compact prompt) that fits `budget` tokens, starting
// at a boundary, with a note in front saying what was left out. When not even the last message
// fits, it is cut down rather than sent whole.
std::vector<provider::Message> fit_input(std::vector<provider::Message> msgs, std::int64_t budget) {
    if (budget <= 0 || msgs.empty() || bytes_tokens(msgs) <= budget) {
        return msgs;
    }
    constexpr std::int64_t kNoteTokens = 64;
    const auto room = std::max<std::int64_t>(budget - kNoteTokens, 0);
    std::optional<std::size_t> start;
    std::int64_t used = 0;
    for (std::size_t i = msgs.size(); i-- > 0;) {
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
            msgs.back() = user_message(std::move(text));
        }
        cut_to(msgs.back(), room);
    }
    std::vector<provider::Message> out;
    out.push_back(user_message(std::format(
        "[{} earlier messages are left out: they do not fit the compact model's input. Summarise "
        "what follows; the goal and done-when are pinned separately.]",
        *start)));
    auto first = *start;
    if (msgs[first].role == provider::Role::user) {
        // Two user turns in a row are not allowed everywhere: fold the note into the first.
        out.back().parts.insert(out.back().parts.end(),
                                std::make_move_iterator(msgs[first].parts.begin()),
                                std::make_move_iterator(msgs[first].parts.end()));
        ++first;
    }
    out.insert(out.end(),
               std::make_move_iterator(msgs.begin() + static_cast<std::ptrdiff_t>(first)),
               std::make_move_iterator(msgs.end()));
    return out;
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

std::optional<std::int64_t>
compact_threshold(const CompactPolicy& policy, std::int64_t window, std::int64_t max_output) {
    switch (policy.mode) {
    case CompactPolicy::Mode::off:
        return std::nullopt;
    case CompactPolicy::Mode::percent:
        return window * policy.percent / 100;
    case CompactPolicy::Mode::automatic:
        break;
    }
    if (window > kLongWindow) {
        return window * 70 / 100; // long windows get slow and blurry past 70 %
    }
    // Only at the limit: the next request plus its output plus a 5 % margin would not fit.
    return window - max_output - window * 5 / 100;
}

std::int64_t estimate_tokens(std::span<const provider::Message> history) {
    std::int64_t base = 0;
    std::size_t from = 0;
    for (std::size_t i = history.size(); i-- > 0;) {
        const auto& u = history[i].usage;
        auto reported = u.in + u.cache_read + u.cache_write + u.out;
        if (history[i].role == provider::Role::assistant && reported > 0) {
            base = reported;
            from = i + 1;
            break;
        }
    }
    std::size_t bytes = 0;
    for (auto i = from; i < history.size(); ++i) {
        bytes += wire_bytes(history[i]);
    }
    return base + bytes_to_tokens(bytes);
}

std::size_t elide_old_tool_output(std::vector<provider::Message>& history, std::size_t keep_turns) {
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
    for (std::size_t i = 0; i < cutoff; ++i) {
        for (auto& part : history[i].parts) {
            if (const auto* c = std::get_if<provider::ToolCall>(&part)) {
                names[c->id] = c->name;
            } else if (auto* r = std::get_if<provider::ToolResult>(&part)) {
                if (r->content.starts_with("[elided: ")) {
                    continue;
                }
                auto it = names.find(r->call_id);
                auto tool = it == names.end() ? std::string("tool") : it->second;
                r->content = std::format("[elided: {} {}]", tool, first_line(r->content));
                ++elided;
            }
        }
    }
    if (elided > 0) {
        forget_usage(history);
    }
    return elided;
}

std::string Pins::render() const {
    std::string out;
    if (!goal.empty()) {
        out += std::format("Goal (still in force after compaction):\n{}\n", goal);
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
    if (!todo.empty()) {
        out += "Todo list, as it stands:\n" + tools::render_todo(todo);
    }
    out += brief;
    return out;
}

std::int64_t last_exchange_tokens(std::span<const provider::Message> history) {
    std::int64_t sum = 0;
    for (const auto& message : std::views::reverse(history)) {
        sum += bytes_to_tokens(wire_bytes(message));
        if (message.role == provider::Role::assistant) {
            break;
        }
    }
    return sum;
}

std::size_t verbatim_tail_start(std::span<const provider::Message> history, std::int64_t budget) {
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

boost::asio::awaitable<std::expected<void, Failure>>
Compactor::summarise(std::vector<provider::Message>& history,
                     std::string_view system,
                     const Pins& pins,
                     std::int64_t keep) {
    auto tail = verbatim_tail_start(history, keep);
    // The summary request: the history (the cached prefix; past the compact model's input, the
    // newest part that fits next to the prompt and system text), then the compact prompt last.
    const auto reserved = bytes_to_tokens(prompt_.size() + system.size()) + 16;
    provider::Request req;
    const auto model = model_();
    auto budget = input_budget_;
    bool sees = false; // pictures go only to a model known to take them: a refusal ends the run
    if (budget == 0) {
        const auto limits = co_await provider_.limits(model);
        sees = limits.images == true;
        if (limits.max_output > 0) {
            req.max_tokens = std::min(req.max_tokens, limits.max_output);
        }
        if (limits.window > 0) {
            req.max_tokens = std::min(req.max_tokens, limits.window / 4);
            // A tenth spare: sizes are estimated from bytes, and this request must not overflow.
            budget = std::max<std::int64_t>(limits.window * 9 / 10 - req.max_tokens, reserved + 1);
        }
    }
    auto request_msgs =
        fit_input(history, budget <= 0 ? 0 : std::max<std::int64_t>(budget - reserved, 1));
    if (!sees) {
        for (auto& m : request_msgs) {
            (void)drop_images(m, "[image left out of what is summarised]");
        }
    }
    if (!request_msgs.empty() && request_msgs.back().role == provider::Role::user) {
        request_msgs.back().parts.emplace_back(provider::Text{"\n\n" + prompt_});
    } else {
        request_msgs.push_back(user_message(prompt_));
    }
    req.model = model;
    req.system = std::string(system);
    req.messages = std::move(request_msgs);
    provider::NullSink sink; // the summary goes into the history: nobody watches it type
    auto reply = co_await provider_.stream(req, sink);
    if (!reply) {
        co_return std::unexpected(failure_of(reply.error(), "compaction failed: "));
    }
    if (reply->stop == provider::StopReason::max_tokens ||
        reply->stop == provider::StopReason::error) {
        // An incomplete or failed summary never replaces the history it was to stand for.
        co_return std::unexpected(
            Failure{.message = std::format("compaction failed: the compact model's reply {}",
                                           reply->stop == provider::StopReason::error
                                               ? "ended with an error"
                                               : "was cut at its output limit"),
                    .cause = cause_of(reply->stop)});
    }
    auto summary = provider::text_of(*reply);
    if (summary.empty()) {
        co_return std::unexpected(
            Failure{.message = "compaction failed: the compact model returned no text"});
    }
    std::vector<provider::Message> next;
    std::string head = "Summary of the session so far (compacted):\n\n" + summary;
    if (!pins.empty()) {
        head += "\n\n" + pins.render();
    }
    next.push_back(user_message(std::move(head)));
    if (tail == history.size() || history[tail].role != provider::Role::assistant) {
        provider::Message ack;
        ack.role = provider::Role::assistant;
        ack.parts.emplace_back(provider::Text{"Understood; continuing from the summary."});
        next.push_back(std::move(ack));
    }
    const auto kept = next.size();
    for (auto i = tail; i < history.size(); ++i) {
        next.push_back(std::move(history[i]));
    }
    forget_usage(std::span(next).subspan(kept));
    if (next.back().role == provider::Role::assistant) {
        next.push_back(user_message("Continue from the summary."));
    }
    history = std::move(next);
    co_return std::expected<void, Failure>{};
}

} // namespace lol::agent
