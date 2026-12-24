#include "lol/agent/repeat.hpp"

#include "lol/agent/batch.hpp"
#include "lol/agent/history.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <ranges>

namespace lol::agent {

namespace {

constexpr std::string_view kHead = "[unchanged: the same ";
constexpr std::string_view kBytes = " bytes as this call brought ";
constexpr std::string_view kStep = " step"; // or steps
constexpr std::string_view kInReply = " bytes as the same call above in this reply]";
constexpr std::string_view kAbove = " above, still there: read them there]";
constexpr std::string_view kGone =
    "[unchanged then, and gone since with the older messages: call it again if you need it]";

// The calls the results of message `at` answer: those of the reply before it.
const provider::Message* reply_before(const provider::Messages& history, std::size_t at) {
    for (auto i = at; i-- > 0;) {
        if (history[i].role == provider::Role::assistant) {
            return &history[i];
        }
    }
    return nullptr;
}

const provider::ToolCall*
call_answered(const provider::Messages& history, std::size_t at, std::string_view id) {
    const auto* reply = reply_before(history, at);
    if (reply == nullptr) {
        return nullptr;
    }
    const auto calls = tool_calls_of(*reply);
    const auto it =
        std::ranges::find(calls, id, [](const auto* c) { return std::string_view(c->id); });
    return it == calls.end() ? nullptr : *it;
}

// The `bytes` bytes that the answers to `call` in message `at` begin with, behind the first line of
// a `bash` one: empty when there are none, or when two answers differ there.
std::string_view brought_by(const provider::Messages& history,
                            std::size_t at,
                            const provider::ToolCall& call,
                            std::string_view tool,
                            std::size_t bytes) {
    std::string_view out;
    for (const auto& part : history[at].parts) {
        const auto* r = std::get_if<provider::ToolResult>(&part);
        const auto* answered = r == nullptr ? nullptr : call_answered(history, at, r->call_id);
        if (answered == nullptr || !same_call(*answered, call)) {
            continue;
        }
        const auto body = repeatable(tool, r->content).substr(0, bytes);
        if (body.size() < bytes) {
            continue;
        }
        if (!out.empty() && out != body) {
            return {};
        }
        out = body;
    }
    return out;
}

struct Line {
    std::size_t from = 0; // in the text it is in
    std::size_t size = 0;
    std::size_t bytes = 0;
    std::size_t steps = 0; // 0: in the same message
};

// The next line at `from` or later. Only one that starts a line of its own counts: a file that
// quotes such a line is shown with line numbers.
std::optional<Line> next_line(std::string_view text, std::size_t from) {
    for (auto at = text.find(kHead, from); at != text.npos; at = text.find(kHead, at + 1)) {
        if (at > 0 && text[at - 1] != '\n') {
            continue;
        }
        Line line{.from = at};
        auto rest = text.substr(at + kHead.size());
        const auto number = [&rest](std::size_t& n) {
            const auto [end, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), n);
            rest.remove_prefix(static_cast<std::size_t>(end - rest.data()));
            return ec == std::errc{};
        };
        const auto word = [&rest](std::string_view expected) {
            const bool there = rest.starts_with(expected);
            rest.remove_prefix(there ? expected.size() : 0);
            return there;
        };
        if (number(line.bytes) &&
            (word(kInReply) || (word(kBytes) && number(line.steps) && word(kStep) &&
                                (word("s") || true) && word(kAbove)))) {
            line.size = text.size() - at - rest.size();
            return line;
        }
    }
    return std::nullopt;
}

// The message `steps` steps above the results in message `at`, itself for none; nullopt = it is no
// longer there.
std::optional<std::size_t>
steps_above(const provider::Messages& history, std::size_t at, std::size_t steps) {
    if (steps == 0) {
        return at;
    }
    for (auto i = at; i-- > 0;) {
        if (history[i].role == provider::Role::tool && steps == 0) {
            return i;
        }
        if (history[i].role == provider::Role::assistant) {
            if (steps == 0) {
                return std::nullopt; // no results where the line says
            }
            --steps;
        }
    }
    return std::nullopt;
}

} // namespace

bool same_call(const provider::ToolCall& a, const provider::ToolCall& b) {
    return a.name == b.name && a.args == b.args && a.raw_args == b.raw_args;
}

bool is_repeat_line(std::string_view body) {
    return body.starts_with(kHead);
}

std::string_view repeatable(std::string_view tool, std::string_view result) {
    if (tool != "bash") {
        return result;
    }
    const auto first = result.find('\n');
    return first == result.npos ? std::string_view{} : result.substr(first + 1);
}

std::optional<std::size_t> Brought::steps_to(const provider::Messages& history,
                                             const provider::ToolCall& call,
                                             std::string_view tool,
                                             std::uint64_t key,
                                             std::string_view bytes) const {
    const auto it = at_.find(key);
    if (it == at_.end() || it->second >= history.size()) {
        return std::nullopt;
    }
    const auto at = it->second;
    const auto in_batch = [&](const provider::Part& part) {
        const auto* r = std::get_if<provider::ToolResult>(&part);
        const auto* answered = r == nullptr ? nullptr : call_answered(history, at, r->call_id);
        return answered != nullptr && is_batch(answered->name) && r->content.contains(bytes);
    };
    if (brought_by(history, at, call, tool, bytes.size()) != bytes &&
        std::ranges::none_of(history[at].parts, in_batch)) {
        return std::nullopt;
    }
    std::size_t steps = 0;
    for (auto i = at + 1; i < history.size(); ++i) {
        steps += history[i].role == provider::Role::assistant ? 1U : 0U;
    }
    return steps;
}

std::string repeat_line(std::size_t bytes, std::size_t steps) {
    if (steps == 0) {
        return std::format("{}{}{}", kHead, bytes, kInReply);
    }
    return std::format(
        "{}{}{}{}{}{}{}", kHead, bytes, kBytes, steps, kStep, steps == 1 ? "" : "s", kAbove);
}

std::vector<Repeated>
repeated_in(const provider::Messages& history, std::size_t from, std::size_t to) {
    std::vector<Repeated> out;
    for (auto i = from; i < to; ++i) {
        for (const auto& part : history[i].parts) {
            const auto* r = std::get_if<provider::ToolResult>(&part);
            if (r == nullptr) {
                continue;
            }
            for (auto line = next_line(r->content, 0); line;
                 line = next_line(r->content, line->from + line->size)) {
                if (const auto at = steps_above(history, i, line->steps)) {
                    out.push_back({.at = *at, .bytes = line->bytes});
                }
            }
        }
    }
    return out;
}

void bring_repeats_along(provider::Messages& history, std::size_t tail, std::size_t room) {
    for (auto i = history.size(); i-- > tail;) {
        const bool last =
            std::ranges::none_of(history.begin() + static_cast<std::ptrdiff_t>(i),
                                 history.end(),
                                 [](const auto& m) { return m.role == provider::Role::assistant; });
        for (std::size_t p = 0; p < history[i].parts.size(); ++p) {
            const auto* r = std::get_if<provider::ToolResult>(&history[i].parts[p]);
            if (r == nullptr) {
                continue;
            }
            const auto id = r->call_id;
            for (auto line = next_line(r->content, 0); line;) {
                const auto at = steps_above(history, i, line->steps);
                if (at && *at >= tail) { // it stays too
                    line = next_line(r->content, line->from + line->size);
                    continue;
                }
                std::string text(kGone);
                const auto* call = call_answered(history, i, id);
                if (at && call != nullptr && !is_batch(call->name) &&
                    (last || line->bytes <= room)) {
                    // The line stands where the bytes stood: behind the first line, or not.
                    const auto body =
                        brought_by(history, *at, *call, line->from == 0 ? "" : "bash", line->bytes);
                    if (!body.empty()) {
                        text = body;
                        room -= std::min(room, line->bytes);
                    }
                }
                auto& content = std::get<provider::ToolResult>(history.edit(i).parts[p]).content;
                content.replace(line->from, line->size, text);
                r = std::get_if<provider::ToolResult>(&history[i].parts[p]);
                line = next_line(content, line->from + text.size());
            }
        }
    }
}

} // namespace lol::agent
