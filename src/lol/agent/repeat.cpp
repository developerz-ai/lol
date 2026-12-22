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

bool answers(const provider::ToolCall& answered, const provider::ToolCall& call) {
    if (!is_batch(answered.name)) {
        return same_call(answered, call);
    }
    const auto opened = open_batch(answered);
    return opened &&
           std::ranges::any_of(*opened, [&](const auto& inner) { return same_call(inner, call); });
}

struct Line {
    std::size_t from = 0; // in the text it is in
    std::size_t size = 0;
    std::size_t bytes = 0;
    std::size_t steps = 0;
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
        if (number(line.bytes) && word(kBytes) && number(line.steps) && word(kStep) &&
            (word("s") || true) && word(kAbove)) {
            line.size = text.size() - at - rest.size();
            return line;
        }
    }
    return std::nullopt;
}

// The message `steps` steps above the results in message `at`; nullopt = it is no longer there.
std::optional<std::size_t>
steps_above(const provider::Messages& history, std::size_t at, std::size_t steps) {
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

std::optional<std::size_t> steps_to_same(const provider::Messages& history,
                                         const provider::ToolCall& call,
                                         std::string_view body) {
    std::size_t steps = 0;
    for (auto i = history.size(); i-- > 0;) {
        if (history[i].role == provider::Role::assistant) {
            ++steps;
            continue;
        }
        for (const auto& part : history[i].parts) {
            const auto* r = std::get_if<provider::ToolResult>(&part);
            const auto* answered = r == nullptr || r->content.size() < body.size()
                                       ? nullptr
                                       : call_answered(history, i, r->call_id);
            if (answered == nullptr || !answers(*answered, call)) {
                continue;
            }
            // Where bring_repeats_along() takes it from: a match further in would be cut there.
            const std::string_view content = r->content;
            if (is_batch(answered->name)
                    ? content.contains(body)
                    : content.starts_with(body) || repeatable("bash", content).starts_with(body)) {
                return steps;
            }
        }
    }
    return std::nullopt;
}

std::string repeat_line(std::size_t bytes, std::size_t steps) {
    if (steps == 0) {
        return std::format("{}{} bytes as the same call above in this reply]", kHead, bytes);
    }
    return std::format(
        "{}{}{}{}{}{}{}", kHead, bytes, kBytes, steps, kStep, steps == 1 ? "" : "s", kAbove);
}

std::vector<Repeated> repeated_in(const provider::Messages& history, std::size_t from) {
    std::vector<Repeated> out;
    for (auto i = from; i < history.size(); ++i) {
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
                if (at && call != nullptr && (last || line->bytes <= room)) {
                    for (const auto& part : history[*at].parts) {
                        const auto* whole = std::get_if<provider::ToolResult>(&part);
                        const auto* answered = whole == nullptr
                                                   ? nullptr
                                                   : call_answered(history, *at, whole->call_id);
                        // The line stands where the bytes stood: behind the first line, or not.
                        const auto body = whole == nullptr  ? std::string_view{}
                                          : line->from == 0 ? std::string_view(whole->content)
                                                            : repeatable("bash", whole->content);
                        if (answered != nullptr && same_call(*answered, *call) &&
                            body.size() >= line->bytes) {
                            text = body.substr(0, line->bytes);
                            room -= std::min(room, line->bytes);
                            break;
                        }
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
