#include "lol/app/tool_facts.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/app/command_line.hpp"
#include "lol/tools/heavy.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <functional>
#include <initializer_list>
#include <iterator>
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

// What `program` (git, gh) is told to do in a command, past the options before its verb: `gh -R o/r
// pr merge 7` → `pr merge 7`. Empty for another program.
std::span<const std::string> told(std::span<const std::string> words, std::string_view program) {
    words = program_of(words);
    if (words.empty() || std::string_view{words[0]}.substr(words[0].rfind('/') + 1) != program) {
        return {};
    }
    words = words.subspan(1);
    while (!words.empty() && words.front().starts_with('-')) {
        const std::string_view option = words.front();
        const bool takes_value =
            option == "-C" || option == "-c" || option == "-R" || option == "--repo";
        words = words.subspan(std::min<std::size_t>(takes_value ? 2 : 1, words.size()));
    }
    return words;
}

bool starts(std::span<const std::string> words, std::initializer_list<std::string_view> with) {
    return words.size() >= with.size() &&
           std::ranges::equal(words.first(with.size()), with, std::equal_to<std::string_view>{});
}

// --- commands nothing takes back ----------------------------------------------------------------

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
    words = program_of(words);
    if (words.empty()) {
        return false;
    }
    const auto name = std::string_view{words.front()}.substr(words.front().rfind('/') + 1);
    const auto args = words.subspan(1);
    if (name == "rm" || name == "rmdir" || name == "unlink" || name == "shred") {
        return true;
    }
    if (name == "git") {
        return git_is_final(told(words, name));
    }
    if (name == "gh") {
        return gh_is_final(told(words, name));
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

// A command that cannot be taken back: as the shell reads it, and as it is shown.
struct Final {
    Words words;
    std::string shown;
};

// The commands of `line` that delete, restore over, or publish something.
std::vector<Final> finals(std::string_view line, int depth) {
    std::vector<Final> out;
    for (const auto& command : commands_of(line)) {
        if (auto words = words_of(command.text); is_final(words, depth)) {
            out.push_back({.words = std::move(words), .shown = one_line(command.text)});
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

namespace {

// The words of a command that are no option, nor the value of one of `with_value`.
std::vector<std::string_view> operands(std::span<const std::string> words,
                                       std::span<const std::string_view> with_value) {
    std::vector<std::string_view> out;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (words[i].contains('>')) {
            i += words[i].ends_with('>') ? 1U : 0U; // `2>&1`, `> file`
        } else if (!words[i].starts_with('-')) {
            out.emplace_back(words[i]);
        } else {
            i += std::ranges::contains(with_value, words[i]) ? 1U : 0U;
        }
    }
    return out;
}

// `7` or `#7`; 0 for a branch, a URL, or for what only the shell knows.
int pr_number(std::string_view operand) {
    operand.remove_prefix(operand.starts_with('#') ? 1 : 0);
    int n = 0;
    const auto [at, ec] = std::from_chars(operand.data(), operand.data() + operand.size(), n);
    return ec == std::errc{} && at == operand.data() + operand.size() ? n : 0;
}

// The PRs whose URLs a command printed. `/pull/new/<branch>` is what GitHub says to a push.
std::vector<int> pull_urls(std::string_view text) {
    constexpr std::string_view kPull = "/pull/";
    std::vector<int> out;
    for (auto at = text.find(kPull); at != text.npos; at = text.find(kPull, at + 1)) {
        if (const auto n = number_after(text.substr(at), kPull);
            n > 0 && !std::ranges::contains(out, n)) {
            out.push_back(n);
        }
    }
    return out;
}

// What a bash call printed, without its `exit=0 (3 ms)`.
std::string_view printed_by(std::string_view result) {
    const auto row = result.find('\n');
    return row == result.npos ? std::string_view{} : result.substr(row + 1);
}

// `gh -R o/r pr merge 7`, or a PR by its URL: it may be another repo, whose #7 is not the one of
// this repo.
bool names_repo(std::span<const std::string> words) {
    return std::ranges::any_of(words, [](const std::string& w) {
        return w.starts_with("-R") || w == "--repo" || w.starts_with("--repo=") ||
               w.starts_with("GH_REPO=") || w.starts_with("https://");
    });
}

// Another branch may be checked out after it.
bool switches(std::span<const std::string> words) {
    const auto git = told(words, "git");
    return starts(git, {"checkout"}) || starts(git, {"switch"}) ||
           starts(told(words, "gh"), {"pr", "checkout"});
}

std::vector<PrEvent> gh_events(std::string_view line, std::string_view result) {
    static constexpr std::array<std::string_view, 8> kMergeValues{
        "-b", "--body", "-F", "--body-file", "-t", "--subject", "-A", "--match-head-commit"};
    const auto exit = agent::bash_exit_code(result);
    if (!exit) {
        return {};
    }
    const auto commands = commands_of(line);
    const LineExits exits(commands, *exit, printed_by(result));
    // A `gh pr create` that worked printed the URL of its PR. With another URL beside it, which is
    // whose is not known.
    const auto urls = pull_urls(result);
    std::size_t creates = 0;
    // `gh pr create && gh pr checks --watch` that ended red: nothing else on the line prints a PR's
    // URL, so one that is there tells that the create worked. Unless it names the PR in its way.
    bool only_creates_tell = !result.contains("already exists");
    for (const auto& command : commands) {
        const auto words = words_of(command.text);
        const auto args = told(words, "gh");
        const bool create = starts(args, {"pr", "create"});
        creates += create ? 1U : 0U;
        only_creates_tell =
            only_creates_tell &&
            (create || starts(args, {"pr", "merge"}) || starts(args, {"pr", "checks"}) ||
             starts(words, {"cd"}) || starts(words, {"tail"}) || starts(words, {"git", "add"}) ||
             starts(words, {"git", "commit"}) || starts(words, {"git", "push"}));
    }
    const bool each_told = urls.size() == creates;
    std::vector<PrEvent> out;
    std::size_t nth = 0;
    bool lost = false; // which PR the branch here has is not known
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto words = words_of(commands[i].text);
        const auto args = told(words, "gh");
        lost = lost || starts(words, {"cd"}) || switches(words);
        if (starts(args, {"pr", "create"})) {
            const auto url = nth++;
            const bool opened = each_told && (only_creates_tell || exits.of(i) == 0);
            lost = !opened || names_repo(words);
            if (opened) {
                out.push_back({.number = lost ? 0 : urls[url]});
            }
        } else if (starts(args, {"pr", "merge"})) {
            if (has_any(args, {"--auto", "--disable-auto", "--help", "-h"}) || exits.of(i) != 0) {
                continue;
            }
            const auto named = operands(args.subspan(2), kMergeValues);
            const bool elsewhere = names_repo(words);
            PrEvent merge{.number = named.empty() || elsewhere ? 0 : pr_number(named.front()),
                          .merged = true,
                          .of_branch = named.empty() && !elsewhere && !lost};
            if (merge.of_branch && !out.empty() && !out.back().merged) {
                merge = {.number = out.back().number, .merged = true}; // opened just before
                out.pop_back();
            }
            out.push_back(merge);
        } else if (starts(args, {"api"}) && result.contains(R"("merged":true)") &&
                   std::ranges::any_of(args, [](const std::string& path) {
                       return path.contains("/pulls/") && path.ends_with("/merge");
                   })) {
            out.push_back({.merged = true}); // its path names a repo
        }
    }
    return out;
}

} // namespace

std::vector<PrEvent> pr_events(const provider::ToolCall& call, const provider::ToolResult& result) {
    const std::string_view said = result.content;
    if (call.name == "bash") {
        return gh_events(arg(call, "command"), said);
    }
    if (call.name != "pr_write" || result.is_error) {
        return {};
    }
    if (said.starts_with("created PR #")) {
        return {{.number = number_after(said, "PR #")}};
    }
    // "queued to merge" and an unread state are not merges yet.
    if (said.starts_with("PR #") && agent::first_line(said).contains(" merged: ")) {
        return {{.number = number_after(said, "PR #"), .merged = true}};
    }
    return {};
}

std::optional<int> seen_merged(const provider::ToolCall& call, const provider::ToolResult& result) {
    if (call.name == "pr") {
        const auto entry = agent::pr_entry_of_status(result.content);
        return entry && entry->state == "merged" ? std::optional{entry->number} : std::nullopt;
    }
    if (call.name != "bash") {
        return std::nullopt;
    }
    static constexpr std::array<std::string_view, 5> kViewValues{
        "--json", "-q", "--jq", "-t", "--template"};
    std::optional<int> number;
    bool state_alone = false; // `-q .state`: a bare `MERGED` is the state, and no title
    const auto line = arg(call, "command");
    for (const auto& command : commands_of(line)) {
        const auto words = words_of(command.text);
        const auto args = told(words, "gh");
        if (!starts(args, {"pr", "view"})) {
            continue;
        }
        if (number || names_repo(words)) {
            return std::nullopt; // which of them says so is not known, nor of which repo it is
        }
        state_alone = std::ranges::any_of(
            args, [](const auto& w) { return w.ends_with(".state") && !w.contains(','); });
        const auto named = operands(args.subspan(2), kViewValues);
        number = named.empty() ? 0 : pr_number(named.front());
    }
    if (!number) {
        return std::nullopt;
    }
    const auto said = printed_by(result.content);
    if (*number == 0) {
        number = std::max(number_after(said, "\nnumber:\t"), number_after(said, R"("number":)"));
    }
    const bool merged = said.contains(R"("state":"MERGED")") || said.contains("state:\tMERGED") ||
                        said.contains(R"("mergedAt":"2)") ||
                        (state_alone && std::format("\n{}\n", said).contains("\nMERGED\n"));
    return merged && *number > 0 ? number : std::nullopt;
}

std::vector<std::string> opened_trees(const provider::ToolCall& call) {
    std::vector<std::string> out;
    const auto line = call.name == "bash" ? arg(call, "command") : std::string{};
    for (const auto& command : commands_of(line)) {
        const auto words = words_of(command.text);
        const auto git = told(words, "git");
        if (!starts(git, {"worktree", "add"})) {
            continue;
        }
        for (std::size_t i = 2; i < git.size(); ++i) {
            if (git[i] == "-b" || git[i] == "-B" || git[i] == "--reason") {
                ++i; // and its value
            } else if (!git[i].starts_with('-')) {
                out.push_back(git[i]);
                break; // what follows is the commit
            }
        }
    }
    return out;
}

bool changes_branch(const provider::ToolCall& call) {
    const auto line = call.name == "bash" ? arg(call, "command") : std::string{};
    return std::ranges::any_of(
        commands_of(line), [](const Command& command) { return switches(words_of(command.text)); });
}

namespace {

bool changes_files(std::span<const std::string> words) {
    const auto program = program_of(words);
    if (program.empty()) {
        return false;
    }
    const auto git = told(words, "git");
    if (!git.empty()) {
        const std::string_view verb = git.front();
        const auto args = git.subspan(1);
        static constexpr std::array<std::string_view, 9> kChange{
            "merge", "pull", "rebase", "cherry-pick", "revert", "apply", "am", "stash", "clean"};
        return std::ranges::contains(kChange, verb) || verb == "rm" || verb == "mv" ||
               (verb == "restore" &&
                (!has_any(args, {"--staged", "-S"}) || has_any(args, {"--worktree", "-W"}))) ||
               (verb == "reset" && has_any(args, {"--hard", "--merge", "--keep"})) ||
               ((verb == "checkout" || verb == "switch") &&
                !has_any(args, {"-b", "-B", "-c", "-C", "--orphan"}));
    }
    return program.front() == "patch" || (program.front() == "sed" && has_flag(words, 'i'));
}

} // namespace

TreeChange tree_change(const provider::ToolCall& call) {
    const auto line = call.name == "bash" ? arg(call, "command") : std::string{};
    bool checked = false;
    auto out = TreeChange::none;
    for (const auto& command : commands_of(line)) {
        if (changes_files(words_of(command.text))) {
            out = checked ? TreeChange::after_checks : TreeChange::before_checks;
        }
        checked = checked || tools::is_heavy(command.text, {});
    }
    return out;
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
    return std::ranges::any_of(commands_of(line), [](const Command& command) {
        const auto words = words_of(command.text);
        const auto git = told(words, "git");
        const auto gh = told(words, "gh");
        return starts(git, {"commit"}) || starts(git, {"push"}) || starts(git, {"merge"}) ||
               starts(git, {"checkout", "-b"}) || starts(git, {"switch", "-c"}) ||
               starts(git, {"worktree", "add"}) || starts(gh, {"pr", "create"}) ||
               starts(gh, {"pr", "merge"});
    });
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

namespace {

// `make test 2>&1` → `make test`: where the output went is no part of the check's name.
std::string_view without_redirects(std::string_view command) {
    for (;;) {
        command = command.substr(0, command.find_last_not_of(' ') + 1);
        const auto gap = command.rfind(' ');
        if (gap == command.npos) {
            return command;
        }
        const auto last = command.substr(gap + 1);
        if (last.find_first_of("'\"") != last.npos) {
            return command;
        }
        const auto redirects = [](std::string_view word) {
            const auto arrow = word.find('>');
            return arrow != word.npos && word.find_first_not_of("012&") == arrow;
        };
        if (redirects(last)) {
            command = command.substr(0, gap);
            continue;
        }
        const auto rest = command.substr(0, command.find_last_not_of(' ', gap) + 1);
        const auto before = rest.substr(rest.rfind(' ') + 1);
        if (!redirects(before) || !before.ends_with('>')) { // `> file`
            return command;
        }
        command = rest.substr(0, rest.size() - before.size());
    }
}

} // namespace

std::vector<CheckFact> check_facts(const provider::ToolCall& call,
                                   const provider::ToolResult& result) {
    const auto exit = agent::bash_exit_code(result.content);
    if (call.name != "bash" || !exit) {
        return {};
    }
    const auto line = arg(call, "command");
    const auto commands = commands_of(line);
    const LineExits exits(commands, *exit, printed_by(result.content));
    std::vector<CheckFact> out;
    std::string where; // the `cd` it runs behind: the same check elsewhere is another check
    // Behind a `cd` that failed it ran here, or not at all: the shell says so, if it may.
    bool lost = printed_by(result.content).contains(": cd: ");
    for (std::size_t i = 0; i < commands.size();) {
        const auto [first, last] = exits.list_of(i);
        std::optional<int> code;
        std::string checks; // what is known to have run, by name
        std::string hidden; // whose end is not known
        std::string all;    // when something failed, any part of it may have
        const auto add = [](std::string& to, std::string_view what) {
            to += (to.empty() ? "" : " && ") + std::string{what};
        };
        for (; i < last; ++i) {
            const auto text = one_line(commands[i].text);
            const bool in_pipe = i > first && commands[i - 1].then == Then::pipe;
            if (text.starts_with("cd ")) {
                where = text;
                lost = lost || text.contains('>');
                continue;
            }
            if (!tools::is_heavy(commands[i].text, {})) {
                if (!in_pipe) {
                    add(all, text);
                }
                continue;
            }
            const auto name = without_redirects(text);
            add(all, name);
            const auto of = where.empty() || !lost ? exits.of(i) : std::nullopt;
            add(of ? checks : hidden, name);
            code = code.value_or(0) == 0 && of ? of : code;
        }
        const auto tell = [&](const std::string& name, std::optional<int> ended) {
            const auto whole = where.empty() ? name : where + " && " + name;
            out.push_back({.command = whole, .exit = ended});
        };
        if (code) {
            tell(*code == 0 ? checks : all, code);
        }
        if (!hidden.empty() && code.value_or(0) == 0) {
            tell(hidden, std::nullopt);
        }
    }
    return out;
}

namespace {

// A check that failed behind a command that worked: `make test | tail -5` ends 0.
std::optional<CheckFact> hidden_red(const provider::ToolCall& call,
                                    const provider::ToolResult& result) {
    if (result.is_error) {
        return std::nullopt;
    }
    for (auto& check : check_facts(call, result)) {
        if (check.exit.value_or(0) != 0) {
            return std::move(check);
        }
    }
    return std::nullopt;
}

} // namespace

ui::ToolLine tool_line_of(const provider::ToolCall& call, const provider::ToolResult& result) {
    const auto red = hidden_red(call, result);
    ui::ToolLine line{.ok = !result.is_error && !red,
                      .name = call.name,
                      .summary = call_summary(call),
                      .output = result.content};
    const auto prs = pr_events(call, result);
    std::string ran; // what cannot be taken back, however long the command around it is
    for (const auto& f :
         call.name == "bash" ? finals(arg(call, "command"), 0) : std::vector<Final>{}) {
        if (prs.empty() || !goes_with_pr(f.words)) {
            ran += (ran.empty() ? "" : "; ") + f.shown;
        }
    }
    if (!prs.empty()) {
        line.name = "PR";
        line.summary.clear();
        for (const auto& pr : prs) {
            line.summary += (line.summary.empty() ? "" : " · ") +
                            (pr.number > 0 ? std::format("#{} ", pr.number) : "") +
                            (pr.merged ? "merged" : "opened");
        }
        line.summary += ran.empty() ? "" : " · " + ran;
        if (red) {
            line.summary += std::format(
                " · {} (exit {})", agent::first_line(red->command, 80), red->exit.value_or(0));
        }
        return line;
    }
    if (!ran.empty() && line.ok) {
        line.summary = std::move(ran);
    } else if (!line.summary.contains(ran)) { // another part of it may be what failed
        line.summary += " · " + ran;
    }
    if (const auto edit = edit_fact(call, result)) {
        line.note = std::format("+{}", edit->added);
        if (edit->removed > 0) {
            line.note += std::format(" −{}", edit->removed);
        }
    } else if (red) {
        line.note = std::format("(exit {})", red->exit.value_or(0));
    } else if (const auto exit = agent::bash_exit_code(result.content);
               call.name == "bash" && exit.value_or(0) != 0) {
        line.note = std::format("(exit {})", *exit);
    } else if (result.is_error) {
        line.summary += (line.summary.empty() ? "" : ": ") +
                        std::string{agent::first_line(result.content, 120)};
    }
    return line;
}

std::string diff_of(const provider::ToolCall& call, const provider::ToolResult& result) {
    if (result.is_error) {
        return {};
    }
    if (call.name == "write") {
        return ui::change_lines("", arg(call, "content"));
    }
    std::string out;
    const auto* edits = call.name == "edit" ? call.args.if_contains("edits") : nullptr;
    if (edits == nullptr || !edits->is_array()) {
        return out;
    }
    for (const auto& edit : edits->get_array()) {
        const auto* const o = edit.if_object();
        const auto text = [o](std::string_view key) -> std::string_view {
            const auto* const v = o == nullptr ? nullptr : o->if_contains(key);
            return v != nullptr && v->is_string() ? std::string_view{v->get_string()} : "";
        };
        out += (out.empty() ? "" : "@@\n") + ui::change_lines(text("old"), text("new"));
    }
    return out;
}

bool worth_showing(const provider::ToolCall& call, const provider::ToolResult& result) {
    return result.is_error || edits(call) || call.name == "pr_write" ||
           !pr_events(call, result).empty() || !final_commands(call).empty() ||
           hidden_red(call, result);
}

} // namespace lol::app
