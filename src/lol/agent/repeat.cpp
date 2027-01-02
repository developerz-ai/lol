#include "lol/agent/repeat.hpp"

#include "lol/agent/batch.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <span>

namespace lol::agent {

namespace {

constexpr std::string_view kHead = "[unchanged: the same ";
constexpr std::string_view kBytes = " bytes as this call brought ";
constexpr std::string_view kStep = " step"; // or steps
constexpr std::string_view kInReply = " bytes as the same call above in this reply]";
constexpr std::string_view kAbove = " above, still there: read them there]";
constexpr std::string_view kGone =
    "[unchanged then, and gone since with the older messages: call it again if you need it]";

constexpr bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

constexpr bool is_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// The size of the path `rest` starts with, when it is one below a temp directory: pytest, mktemp
// and a build in a sandbox work in a new one each time. 0: it is none.
std::size_t temp_path(std::string_view rest, std::string_view temp) {
    static constexpr std::array<std::string_view, 6> kTemp{
        "/tmp", "/var/tmp", "/dev/shm", "/var/folders", "/private/tmp", "/private/var"};
    while (temp.ends_with('/')) {
        temp.remove_suffix(1);
    }
    const auto below = [rest](std::string_view dir) {
        return !dir.empty() && rest.starts_with(dir) && rest.substr(dir.size()).starts_with('/');
    };
    if (!below(temp) && std::ranges::none_of(kTemp, below)) {
        return 0;
    }
    return std::min(rest.find_first_of(" \t\r\"'`\\<>()[]{},;:|"), rest.size());
}

// The size of the name `rest` starts with, when no person gave it: a UUID, or seven and more hex
// digits with a letter and a number among them (a container, a hash). 0: it is none.
std::size_t drawn_name(std::string_view rest) {
    static constexpr std::string_view kDigits = "0123456789";
    static constexpr std::string_view kHex = "0123456789abcdefABCDEF";
    const auto hex_from = [rest](std::size_t from) {
        return std::min(rest.find_first_not_of(kHex, from), rest.size()) - from;
    };
    const auto ends_at = [rest](std::size_t at) {
        return at == rest.size() || !(is_digit(rest[at]) || is_letter(rest[at]));
    };
    const auto first = hex_from(0);
    std::size_t uuid = first == 8 ? first : 0;
    for (const std::size_t size : {4UZ, 4UZ, 4UZ, 12UZ}) {
        const bool goes_on =
            uuid != 0 && rest.substr(uuid).starts_with('-') && hex_from(uuid + 1) == size;
        uuid = goes_on ? uuid + 1 + size : 0;
    }
    if (uuid != 0 && ends_at(uuid)) {
        return uuid;
    }
    const auto name = rest.substr(0, first);
    const bool drawn = first >= 7 && ends_at(first) && name.find_first_of(kDigits) != name.npos &&
                       name.find_first_not_of(kDigits) != name.npos;
    return drawn ? first : 0;
}

// The size of what makes the name of a call's file the only one, when `rest` starts with it: `-2`
// of `call_0-2.txt`, `.2` of `call_0.2.log`. 0: it does not.
std::size_t file_number(std::string_view rest) {
    if (!rest.starts_with('-') && !rest.starts_with('.')) {
        return 0;
    }
    const auto end = std::min(rest.find_first_not_of("0123456789", 1), rest.size());
    return end > 1 && rest.substr(end).starts_with('.') ? end : 0;
}

// How many bytes of `line` from `at` on are another at each run (gist()); 0: none are.
std::size_t passing(std::string_view line,
                    std::size_t at,
                    std::span<const std::string_view> names,
                    std::string_view temp) {
    const auto rest = line.substr(at);
    for (const auto name : names) {
        if (!name.empty() && rest.starts_with(name)) {
            return name.size() + file_number(rest.substr(name.size()));
        }
    }
    const char before = at > 0 ? line[at - 1] : ' ';
    if (!is_digit(before) && !is_letter(before)) {
        // `./tmp/x`, `~/tmp/x` and `$DIR/tmp/x` are in no temp directory.
        const auto path = std::string_view("_-.~})*").contains(before) ? 0 : temp_path(rest, temp);
        if (const auto size = path != 0 ? path : drawn_name(rest); size != 0) {
            return size;
        }
    }
    if (!is_digit(rest.front()) || (at > 0 && is_digit(line[at - 1]))) {
        return 0;
    }
    if (rest.starts_with("0x")) { // an address
        return std::min(rest.find_first_not_of("0123456789abcdefABCDEF", 2), rest.size());
    }
    std::size_t end = 0;
    bool joined = false; // `0.12`, `12:31:05`
    while (end < rest.size() &&
           (is_digit(rest[end]) || ((rest[end] == '.' || rest[end] == ':') &&
                                    end + 1 < rest.size() && is_digit(rest[end + 1])))) {
        joined = joined || !is_digit(rest[end]);
        ++end;
    }
    static constexpr std::array<std::string_view, 20> kUnits{
        "ns",  "us",   "µs",     "ms",      "s", "sec", "secs", "second", "seconds", "m",
        "min", "mins", "minute", "minutes", "h", "hr",  "hrs",  "hour",   "hours",   "msec"};
    const auto from = end + (end < rest.size() && rest[end] == ' ' ? 1 : 0);
    auto to = from;
    while (to < rest.size() &&
           (is_letter(rest[to]) || static_cast<unsigned char>(rest[to]) >= 0x80)) {
        ++to;
    }
    if (std::ranges::contains(kUnits, rest.substr(from, to - from))) {
        return to;
    }
    return joined || end >= 4 ? end : 0;
}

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

bool says_it_again(std::string_view was, std::string_view now) {
    const auto line = was.starts_with(kHead) ? next_line(was, 0) : std::nullopt;
    // What stands behind the line (a reminder) stays behind the result.
    return line && now.size() == line->bytes + was.size() - line->size &&
           now.ends_with(was.substr(line->size));
}

std::string_view repeatable(std::string_view tool, std::string_view result) {
    if (tool != "bash") {
        return result;
    }
    const auto first = result.find('\n');
    return first == result.npos ? std::string_view{} : result.substr(first + 1);
}

std::uint64_t gist(std::string_view result, std::string_view call_id, std::string_view temp) {
    const auto log = call_id.empty() ? std::string{} : tools::safe_stem(call_id);
    const auto saved = tools::readable_stem(call_id);
    const std::array names{call_id, std::string_view{log}, std::string_view{saved}};
    std::uint64_t sum = 0;
    while (!result.empty()) {
        const auto line = next_piece(result, '\n');
        std::uint64_t hash = fnv1a({});
        std::size_t kept = 0; // of the line, what is in the hash or was left out of it
        for (std::size_t at = 0; at < line.size();) {
            const auto size = passing(line, at, names, temp);
            if (size == 0) {
                ++at;
                continue;
            }
            // `1 min 3 s` is as long a wait as `59 s`: one mark for all that stand together.
            const bool goes_on = kept > 0 && trim(line.substr(kept, at - kept)).empty();
            if (!goes_on) {
                hash = fnv1a("#", fnv1a(line.substr(kept, at - kept), hash));
            }
            at += size;
            kept = at;
        }
        sum += fnv1a(line.substr(kept), hash);
    }
    return sum;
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
