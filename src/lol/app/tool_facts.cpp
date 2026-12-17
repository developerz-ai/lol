#include "lol/app/tool_facts.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/tools/heavy.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <initializer_list>
#include <iterator>
#include <set>
#include <span>
#include <utility>
#include <vector>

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

// A shell line taken apart, as far as this needs it.
struct ShellLine {
    std::vector<std::string_view> commands; // each simple command, as written
    // Exit 0 means that every one of them succeeded: it is one, or they are joined by `&&`. After
    // `;`, `||`, `|`, `&` or a new line it can be another command's.
    bool exits_as_one = true;
};

// The delimiter of the here-document that `rest` opens (`<<EOF`, `<<-'EOF'`); empty for none.
std::string_view heredoc(std::string_view rest) {
    if (!rest.starts_with("<<") || rest.starts_with("<<<")) {
        return {};
    }
    rest.remove_prefix(rest.starts_with("<<-") ? 3 : 2);
    rest.remove_prefix(std::min(rest.find_first_not_of(" \t\\\"'"), rest.size()));
    return rest.substr(0, rest.find_first_of(" \t\n\\\"';&|<>()"));
}

// Where the here-document whose body starts at `at` ends: the newline after its last line. npos
// when nothing closes it, as it is none then: `$((a << b))`.
std::size_t heredoc_end(std::string_view line, std::size_t at, std::string_view delimiter) {
    while (at < line.size()) {
        const auto end = std::min(line.find('\n', at), line.size());
        auto row = line.substr(at, end - at);
        row.remove_prefix(std::min(row.find_first_not_of('\t'), row.size()));
        if (row == delimiter) {
            return end;
        }
        at = end + 1;
    }
    return std::string_view::npos;
}

// Drops what can stand before a command: blanks, `(`, and a line that goes on (`\` and a newline).
void skip_blank(std::string_view& command) {
    for (;;) {
        command.remove_prefix(std::min(command.find_first_not_of(" \t\n("), command.size()));
        if (!command.starts_with("\\\n")) {
            return;
        }
        command.remove_prefix(2);
    }
}

// `nest`: a `"$(…` is a shell of its own, part of its word. Off when its parentheses never close
// (`${x%(*}` opens one): the line is read again without it.
ShellLine shell_line(std::string_view line, bool nest = true) {
    while (!line.empty() && std::string_view{" \t\n"}.contains(line.back())) {
        line.remove_suffix(1);
    }
    ShellLine out;
    std::size_t begin = 0;
    const auto cut = [&](std::size_t end) {
        auto command = line.substr(begin, end - begin);
        skip_blank(command);
        if (!command.empty()) {
            out.commands.push_back(command);
        }
    };
    char quote = 0;
    // The open parentheses of each `"$(…` this is in: a shell of its own, part of that word.
    std::vector<int> nested;
    std::string_view document; // a here-document whose body starts on the next line
    std::set<std::string_view> unclosed;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        const char next = i + 1 < line.size() ? line[i + 1] : '\0';
        if (c == '\\' && quote != '\'') {
            ++i;
        } else if (nest && quote == '"' && c == '$' && next == '(') {
            nested.push_back(0);
            quote = 0;
            ++i;
        } else if (quote != 0) {
            quote = c == quote ? '\0' : quote;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '#' && (i == 0 || std::string_view{" \t\n;&|("}.contains(line[i - 1]))) {
            // A comment: an apostrophe in it quotes nothing.
            const auto end = std::min(line.find('\n', i), line.size());
            if (nested.empty()) {
                cut(i);
                begin = end;
            }
            i = end - 1;
        } else if (c == '<' && next == '<') {
            const auto opened = heredoc(line.substr(i));
            document = opened.empty() ? document : opened; // `<<<` is none, and ends none
            i += opened.empty() ? 2U : 1U;
        } else if (c == '\n' && !document.empty()) {
            const auto delimiter = std::exchange(document, {});
            // One that nothing closes is looked for once, however often it comes.
            const auto end = unclosed.contains(delimiter) ? std::string_view::npos
                                                          : heredoc_end(line, i + 1, delimiter);
            if (end == std::string_view::npos) {
                unclosed.insert(delimiter);
                --i; // no here-document: the newline counts as one
                continue;
            }
            if (nested.empty()) {
                cut(i);
                out.exits_as_one = false;
                begin = std::min(end + 1, line.size());
            }
            i = end;
        } else if (!nested.empty()) {
            if (c == '(') {
                ++nested.back();
            } else if (c == ')' && nested.back()-- == 0) {
                nested.pop_back();
                quote = '"';
            }
        } else if (c == '&' && (next == '>' || (i > 0 && line[i - 1] == '>'))) {
            continue; // `&>file`, `2>&1`
        } else if (std::string_view{";|&\n"}.contains(c)) {
            cut(i);
            const bool both = c == '&' && next == '&';
            out.exits_as_one = out.exits_as_one && both;
            i += both ? 1 : 0;
            begin = i + 1;
        }
    }
    if (!nested.empty()) {
        return shell_line(line, false);
    }
    cut(line.size());
    return out;
}

// What follows `name` in the command of `line` that runs it.
std::optional<std::string_view> command_args(const ShellLine& line, std::string_view name) {
    for (auto command : line.commands) {
        for (;;) { // `GH_HOST=h gh …`
            const auto word = command.substr(0, command.find(' '));
            if (!word.contains('=') || word.size() == command.size()) {
                break;
            }
            command.remove_prefix(word.size() + 1);
        }
        if (command.starts_with(name) &&
            (command.size() == name.size() ||
             std::string_view{" \t)"}.contains(command[name.size()]))) {
            return command.substr(name.size());
        }
    }
    return std::nullopt;
}

// --- commands nothing takes back ----------------------------------------------------------------

using Words = std::vector<std::string>;

// The words of one simple command, quotes resolved.
Words words_of(std::string_view command) {
    Words out;
    std::string word;
    bool open = false;
    char quote = 0;
    for (std::size_t i = 0; i < command.size(); ++i) {
        const char c = command[i];
        if (c == '\\' && quote != '\'' && i + 1 < command.size()) {
            if (command[++i] != '\n') { // else the line goes on
                word += command[i];
                open = true;
            }
        } else if (quote != 0) {
            if (c == quote) {
                quote = 0;
            } else {
                word += c;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
            open = true;
        } else if (std::string_view{" \t\r\n()"}.contains(c)) {
            if (open) {
                out.push_back(std::exchange(word, {}));
            }
            open = false;
        } else {
            word += c;
            open = true;
        }
    }
    if (open) {
        out.push_back(std::move(word));
    }
    return out;
}

bool has_any(std::span<const std::string> words, std::initializer_list<std::string_view> any) {
    return std::ranges::any_of(words, [&](const auto& w) { return std::ranges::contains(any, w); });
}

// `-f`, also inside `-xfd`.
bool has_flag(std::span<const std::string> words, char flag) {
    return std::ranges::any_of(words, [flag](const std::string& w) {
        return w.size() > 1 && w[0] == '-' && w[1] != '-' && w.contains(flag);
    });
}

bool git_is_final(std::span<const std::string> args) {
    while (!args.empty() && args.front().starts_with('-')) { // `git -C dir -c k=v …`
        const bool takes_value = args.front() == "-C" || args.front() == "-c";
        args = args.subspan(std::min<std::size_t>(takes_value ? 2 : 1, args.size()));
    }
    if (args.empty()) {
        return false;
    }
    const std::string_view verb = args.front();
    args = args.subspan(1);
    if (verb == "push" || verb == "clean" || verb == "rm" || verb == "restore") {
        return !has_any(args, {"--dry-run"}) && !(verb != "restore" && has_flag(args, 'n'));
    }
    if (verb == "reset") {
        return has_any(args, {"--hard", "--merge", "--keep"});
    }
    if (verb == "checkout" || verb == "switch") {
        if (has_any(args, {"--", "--force", "--discard-changes"}) || has_flag(args, 'f')) {
            return true;
        }
        // `git checkout HEAD~1 a.txt`, `git checkout a.txt`: paths, not a branch to go to.
        return verb == "checkout" && !has_flag(args, 'b') && !has_flag(args, 'B') &&
               (std::ranges::count_if(args, [](const auto& w) { return !w.starts_with('-'); }) >
                    1 ||
                std::ranges::any_of(args, [](const auto& w) { return w.contains('.'); }));
    }
    if (verb == "branch" || verb == "tag") {
        return has_any(args, {"--delete"}) || has_flag(args, 'd') || has_flag(args, 'D');
    }
    if (verb == "worktree") {
        return has_any(args, {"remove"});
    }
    if (verb == "stash") {
        return has_any(args, {"drop", "clear"});
    }
    return false;
}

bool gh_is_final(std::span<const std::string> args) {
    while (!args.empty() && args.front().starts_with('-')) { // `gh -R owner/repo …`
        const bool takes_value = args.front() == "-R" || args.front() == "--repo";
        args = args.subspan(std::min<std::size_t>(takes_value ? 2 : 1, args.size()));
    }
    if (args.size() < 2) {
        return false;
    }
    if (args[0] == "api") { // a body makes it a POST
        return has_any(args,
                       {"POST",
                        "PUT",
                        "PATCH",
                        "DELETE",
                        "-XPOST",
                        "-XPUT",
                        "-XPATCH",
                        "-XDELETE",
                        "-f",
                        "-F",
                        "--field",
                        "--raw-field",
                        "--input"});
    }
    static constexpr std::array<std::string_view, 8> kReads{
        "view", "list", "status", "checks", "diff", "checkout", "watch", "download"};
    static constexpr std::array<std::string_view, 8> kTopics{
        "pr", "issue", "release", "repo", "workflow", "run", "gist", "secret"};
    return std::ranges::contains(kTopics, args[0]) && args[1] != "clone" &&
           !args[1].starts_with('-') && !std::ranges::contains(kReads, args[1]);
}

std::vector<std::string> final_commands(std::string_view line, int depth);

// Does the command delete, restore over, or publish something?
bool is_final(std::span<const std::string> words, int depth) {
    // What runs another command, with the letters of its options that take a value: the words after
    // them are that command.
    struct Runner {
        std::string_view name;
        std::string_view with_value;
    };

    static constexpr std::array<Runner, 17> kRunners{{{"sudo", "ugpCh"},
                                                      {"env", "uC"},
                                                      {"command", ""},
                                                      {"exec", "a"},
                                                      {"nohup", ""},
                                                      {"nice", "n"},
                                                      {"time", "fo"},
                                                      {"timeout", "ks"},
                                                      {"xargs", "InPLsdEa"},
                                                      {"heavy", ""},
                                                      {"then", ""},
                                                      {"do", ""},
                                                      {"else", ""},
                                                      {"if", ""},
                                                      {"while", ""},
                                                      {"!", ""},
                                                      {"{", ""}}};
    const Runner* runner = nullptr;
    while (!words.empty()) {
        const std::string_view word = words.front();
        std::size_t skip = 1;
        if (const auto found = std::ranges::find(kRunners, word, &Runner::name);
            found != kRunners.end()) {
            runner = &*found;
        } else if (runner != nullptr && word.starts_with('-')) {
            skip = word.size() == 2 && runner->with_value.contains(word[1]) ? 2 : 1;
        } else if (!(word.contains('=') &&
                     !word.starts_with('-')) && // `A=1 rm`
                                                // The value of a long option (`--max-procs 4`) or a
                                                // duration (`timeout 5m`).
                   !(runner != nullptr &&
                     word.find_first_of("0123456789") == (word.starts_with('.') ? 1U : 0U) &&
                     word.find_first_not_of("0123456789.smhd") == word.npos)) {
            break;
        }
        words = words.subspan(std::min(skip, words.size()));
    }
    if (words.empty()) {
        return false;
    }
    const auto name = std::string_view{words.front()}.substr(words.front().rfind('/') + 1);
    const auto args = words.subspan(1);
    if (name == "rm" || name == "rmdir" || name == "unlink" || name == "shred") {
        return true;
    }
    if (name == "git") {
        return git_is_final(args);
    }
    if (name == "gh") {
        return gh_is_final(args);
    }
    if (name == "find") {
        const auto exec = std::ranges::find_if(
            args, [](const auto& w) { return w == "-exec" || w == "-execdir" || w == "-ok"; });
        return has_any(args, {"-delete"}) ||
               (exec != args.end() && is_final({std::next(exec), args.end()}, depth));
    }
    if (name == "bash" || name == "sh" || name == "zsh") {
        return depth < 3 && has_flag(args, 'c') && std::ranges::any_of(args, [&](const auto& w) {
                   return w.contains(' ') && !final_commands(w, depth + 1).empty();
               });
    }
    static constexpr std::array<std::string_view, 8> kPublishers{
        "npm", "pnpm", "yarn", "bun", "cargo", "docker", "podman", "gem"};
    return (std::ranges::contains(kPublishers, name) && !args.empty() &&
            (has_any(args.first(1), {"publish", "push", "unpublish", "yank"}) ||
             (name == "yarn" && has_any(args, {"publish"})))) ||
           (name == "twine" && has_any(args, {"upload"}));
}

// `command` as written, on one line: what a long text in it says after its first line is left out.
std::string one_line(std::string_view command) {
    command = command.substr(0, command.find_last_not_of(" \t\n)") + 1);
    std::string out;
    for (std::size_t at = 0; at < command.size();) {
        const auto end = std::min(command.find('\n', at), command.size());
        const auto row = command.substr(at, end - at);
        if (end == command.size() || !row.ends_with('\\')) {
            out += row;
            return out + (end == command.size() ? "" : " …");
        }
        out += row.substr(0, row.size() - 1); // it goes on
        while (out.ends_with(' ')) {
            out.pop_back();
        }
        out += ' ';
        at = std::min(command.find_first_not_of(" \t", end + 1), command.size());
    }
    return out;
}

// A command that cannot be taken back: as the shell reads it, and as it is shown.
struct Final {
    Words words;
    std::string shown;
};

// The commands of `line` that delete, restore over, or publish something.
std::vector<Final> finals(std::string_view line, int depth) {
    std::vector<Final> out;
    for (const auto command : shell_line(line).commands) {
        if (auto words = words_of(command); is_final(words, depth)) {
            out.push_back({.words = std::move(words), .shown = one_line(command)});
        }
    }
    return out;
}

std::vector<std::string> final_commands(std::string_view line, int depth) {
    std::vector<std::string> out;
    for (auto& f : finals(line, depth)) {
        out.push_back(std::move(f.shown));
    }
    return out;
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

namespace {

// What goes with a PR: gh's own PR command, or a push that deletes and overwrites nothing.
bool goes_with_pr(const Words& words) {
    if (words.size() < 2) {
        return false;
    }
    const auto name = std::string_view{words[0]}.substr(words[0].rfind('/') + 1);
    if (name == "gh") {
        return words[1] == "pr";
    }
    return name == "git" && words[1] == "push" && !has_flag(words, 'd') && !has_flag(words, 'f') &&
           std::ranges::none_of(words, [](const std::string& w) {
               return w == "--delete" || w == "--mirror" || w == "--prune" ||
                      w.starts_with("--force") || w.starts_with(':') || w.starts_with('+');
           });
}

} // namespace

std::vector<std::string> final_commands(const provider::ToolCall& call) {
    return call.name == "bash" ? final_commands(arg(call, "command"), 0)
                               : std::vector<std::string>{};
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
    const auto line = arg(call, "command");
    const auto command = shell_line(line);
    if (command_args(command, "gh pr create")) {
        const auto n = number_after(said, "/pull/");
        return n > 0 ? std::optional{PrEvent{.number = n, .merged = false}} : std::nullopt;
    }
    if (const auto rest = command_args(command, "gh pr merge"); rest && !rest->contains("--auto") &&
                                                                command.exits_as_one &&
                                                                agent::bash_exit_code(said) == 0) {
        return PrEvent{.number = number_after(*rest, " "), .merged = true};
    }
    return std::nullopt;
}

bool changes_something(const provider::ToolCall& call) {
    if (edits(call) || call.name == "undo" || call.name == "pr_write") {
        return true;
    }
    if (call.name == "task") {
        return arg(call, "role") != "explore";
    }
    if (call.name != "bash") {
        return false;
    }
    const auto line = arg(call, "command");
    const auto command = shell_line(line);
    return std::ranges::any_of(
        std::to_array<std::string_view>({"git commit",
                                         "git push",
                                         "git merge",
                                         "git checkout -b",
                                         "git switch -c",
                                         "git worktree add",
                                         "gh pr create",
                                         "gh pr merge"}),
        [&](std::string_view name) { return command_args(command, name).has_value(); });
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
    if (!shell_line(line).exits_as_one) {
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
    const auto pr = pr_event(call, result);
    std::string ran; // what cannot be taken back, however long the command around it is
    for (const auto& f :
         call.name == "bash" ? finals(arg(call, "command"), 0) : std::vector<Final>{}) {
        if (!pr || !goes_with_pr(f.words)) {
            ran += (ran.empty() ? "" : "; ") + f.shown;
        }
    }
    if (pr) {
        line.name = "PR";
        line.summary = (pr->number > 0 ? std::format("#{} ", pr->number) : "") +
                       (pr->merged ? "merged" : "opened") + (ran.empty() ? "" : " · " + ran);
        return line;
    }
    if (!ran.empty() && !result.is_error) {
        line.summary = std::move(ran);
    } else if (!line.summary.contains(ran)) { // another part of it may be what failed
        line.summary += " · " + ran;
    }
    if (const auto edit = edit_fact(call, result)) {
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
    return result.is_error || edits(call) || call.name == "pr_write" || pr_event(call, result) ||
           !final_commands(call).empty();
}

} // namespace lol::app
