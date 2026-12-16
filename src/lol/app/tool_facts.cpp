#include "lol/app/tool_facts.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/tools/heavy.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <utility>

namespace lol::app {

namespace {

std::string arg(const provider::ToolCall& call, std::string_view key) {
    const auto* v = call.args.if_contains(key);
    return v != nullptr && v->is_string() ? std::string{v->as_string()} : std::string{};
}

// The number right after `mark`, 0 when there is none.
int number_after(std::string_view text, std::string_view mark) {
    const auto at = text.find(mark);
    if (at == std::string_view::npos) {
        return 0;
    }
    const auto digits = text.substr(at + mark.size());
    int n = 0;
    (void)std::from_chars(digits.data(), digits.data() + digits.size(), n); // no digits: stays 0
    return n;
}

// What follows `name` in a command line, when it is one of its commands.
std::optional<std::string_view> command_args(std::string_view line, std::string_view name) {
    const auto at = line.find(name);
    if (at == std::string_view::npos ||
        (at > 0 && !std::string_view{" ;&|(\n"}.contains(line[at - 1]))) {
        return std::nullopt;
    }
    return line.substr(at + name.size());
}

// Whether exit 0 of `line` means that every command in it succeeded: one command, or several
// joined by `&&`. After `;`, `||`, `|`, `&` or a new line it can be another command's.
bool exits_as_one(std::string_view line) {
    while (!line.empty() && std::string_view{" \t\n"}.contains(line.back())) {
        line.remove_suffix(1);
    }
    char quote = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        const char next = i + 1 < line.size() ? line[i + 1] : '\0';
        if ((c == '\\' && quote != '\'') || (c == '&' && next == '&' && quote == 0)) {
            ++i; // the next one is escaped, or the rest of `&&`
        } else if (quote != 0) {
            quote = c == quote ? '\0' : quote;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '&' && (next == '>' || (i > 0 && line[i - 1] == '>'))) {
            continue; // `&>file`, `2>&1`
        } else if (std::string_view{";|&\n"}.contains(c)) {
            return false;
        }
    }
    return true;
}

bool edits(const provider::ToolCall& call) {
    return call.name == "edit" || call.name == "write";
}

} // namespace

std::string call_summary(const provider::ToolCall& call) {
    for (const auto* key :
         {"command", "path", "pattern", "query", "action", "tool", "role", "to"}) {
        if (const auto v = arg(call, key); !v.empty()) {
            return std::string{agent::first_line(v, 120)};
        }
    }
    return {};
}

std::optional<PrEvent> pr_event(const provider::ToolCall& call,
                                const provider::ToolResult& result) {
    if (result.is_error) {
        return std::nullopt;
    }
    const std::string_view said = result.content;
    if (call.name == "pr_write") {
        if (said.starts_with("created PR #")) {
            return PrEvent{.number = number_after(said, "PR #"), .merged = false};
        }
        // "queued to merge" and an unread state are not merges yet.
        if (said.starts_with("PR #") && agent::first_line(said).contains(" merged: ")) {
            return PrEvent{.number = number_after(said, "PR #"), .merged = true};
        }
        return std::nullopt;
    }
    if (call.name != "bash") {
        return std::nullopt;
    }
    const auto command = arg(call, "command");
    if (command_args(command, "gh pr create")) {
        const auto n = number_after(said, "/pull/");
        return n > 0 ? std::optional{PrEvent{.number = n, .merged = false}} : std::nullopt;
    }
    if (const auto rest = command_args(command, "gh pr merge"); rest && !rest->contains("--auto") &&
                                                                exits_as_one(command) &&
                                                                agent::bash_exit_code(said) == 0) {
        return PrEvent{.number = number_after(*rest, " "), .merged = true};
    }
    return std::nullopt;
}

std::optional<EditFact> edit_fact(const provider::ToolCall& call,
                                  const provider::ToolResult& result) {
    if (result.is_error || !edits(call)) {
        return std::nullopt;
    }
    const std::string_view said = agent::first_line(result.content);
    EditFact fact{.path = arg(call, "path")};
    if (call.name == "write") {
        fact.added = number_after(said, "wrote ");
    } else {
        fact.added = number_after(said, "+");
        fact.removed = number_after(said, "−");
    }
    return fact;
}

std::optional<std::string> check_fact(const provider::ToolCall& call,
                                      const provider::ToolResult& result) {
    const auto exit = agent::bash_exit_code(result.content);
    if (call.name != "bash" || !exit) {
        return std::nullopt;
    }
    const auto line = arg(call, "command");
    if (!exits_as_one(line)) {
        return std::nullopt;
    }
    auto command = std::string_view{line};
    if (const auto cd = command.find(" && ");
        command.starts_with("cd ") && cd != std::string_view::npos) {
        command.remove_prefix(cd + 4);
    }
    // Reading `test/x.sh` is not running it.
    static constexpr std::array<std::string_view, 14> kReaders{"cat",
                                                               "ls",
                                                               "grep",
                                                               "rg",
                                                               "sed",
                                                               "head",
                                                               "tail",
                                                               "find",
                                                               "git",
                                                               "gh",
                                                               "echo",
                                                               "cd",
                                                               "wc",
                                                               "touch"};
    const auto first = command.substr(0, command.find(' '));
    if (std::ranges::contains(kReaders, first) || !tools::is_heavy(command, {})) {
        return std::nullopt;
    }
    // With its `cd`: the same check in another directory is another check.
    return std::format("{} (exit {})", agent::first_line(line, 80), *exit);
}

ui::ToolLine tool_line_of(const provider::ToolCall& call, const provider::ToolResult& result) {
    ui::ToolLine line{.ok = !result.is_error,
                      .name = call.name,
                      .summary = call_summary(call),
                      .output = result.content};
    if (const auto pr = pr_event(call, result)) {
        line.name = "PR";
        line.summary = (pr->number > 0 ? std::format("#{} ", pr->number) : "") +
                       (pr->merged ? "merged" : "opened");
    } else if (const auto edit = edit_fact(call, result)) {
        line.note = std::format("+{}", edit->added);
        if (edit->removed > 0) {
            line.note += std::format(" −{}", edit->removed);
        }
    } else if (const auto exit = agent::bash_exit_code(result.content);
               call.name == "bash" && exit.value_or(0) != 0) {
        line.note = std::format("(exit {})", *exit);
    } else if (result.is_error) {
        line.summary += (line.summary.empty() ? "" : ": ") +
                        std::string{agent::first_line(result.content, 120)};
    }
    return line;
}

bool worth_showing(const provider::ToolCall& call, const provider::ToolResult& result) {
    return result.is_error || edits(call) || call.name == "pr_write" || pr_event(call, result);
}

} // namespace lol::app
