#include "lol/app/tool_facts.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/command_line.hpp"
#include "lol/tools/heavy.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <ranges>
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
    const auto* const dry = call.args.if_contains("dry_run");
    return call.name == "write" ||
           (call.name == "edit" && !(dry != nullptr && dry->is_bool() && dry->get_bool()));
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

// What goes with an opened PR: the command that did it, or a push that deletes and overwrites
// nothing.
bool goes_with_pr(const Words& words) {
    if (words.size() < 2) {
        return false;
    }
    const auto name = std::string_view{words[0]}.substr(words[0].rfind('/') + 1);
    if (name == "gh") {
        return starts(words, {words[0], "pr", "create"});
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

// The PRs whose URLs stand alone on a row, as `gh pr create` prints that of the PR it opened.
std::vector<int> pull_urls(std::string_view text) {
    std::vector<int> out;
    for (const auto part : std::views::split(text, '\n')) {
        const std::string_view row{part};
        if (const auto n = number_after(row, "/pull/");
            n > 0 && row.starts_with("http") && !row.contains(' ')) {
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

// `gh -R o/r pr merge 7`: it may be another repo, whose #7 is not the one of this repo.
bool names_repo(std::span<const std::string> words) {
    return std::ranges::any_of(words, [](const std::string& w) {
        return w.starts_with("-R") || w == "--repo" || w.starts_with("--repo=") ||
               w.starts_with("GH_REPO=");
    });
}

// The PRs that `gh pr create` opened.
std::vector<PrEvent> gh_opened(std::string_view line, std::string_view result) {
    const auto exit = agent::bash_exit_code(result);
    if (!exit) {
        return {};
    }
    const auto commands = commands_of(line);
    const LineExits exits(commands, *exit, printed_by(result));
    const auto urls = pull_urls(printed_by(result));
    std::vector<std::size_t> creates;
    // `gh pr create && gh pr checks --watch` that ended red: nothing else on the line prints a PR's
    // URL, so one that is there tells that the create worked. Unless it names the PR in its way.
    bool only_creates_tell = !result.contains("already exists");
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto words = words_of(commands[i].text);
        const auto args = told(words, "gh");
        if (starts(args, {"pr", "create"})) {
            if (names_repo(words)) {
                return {};
            }
            creates.push_back(i);
            continue;
        }
        only_creates_tell = only_creates_tell &&
                            (starts(args, {"pr", "merge"}) || starts(args, {"pr", "checks"}) ||
                             starts(words, {"cd"}) || starts(words, {"git", "add"}) ||
                             starts(words, {"git", "commit"}) || starts(words, {"git", "push"}));
    }
    std::vector<PrEvent> out;
    if (urls.size() != creates.size()) { // which is whose is not known
        return out;
    }
    for (std::size_t n = 0; n < urls.size(); ++n) {
        if (only_creates_tell || exits.of(creates[n]) == 0) {
            out.push_back({.number = urls[n]});
        }
    }
    return out;
}

} // namespace

std::vector<PrEvent> pr_events(const provider::ToolCall& call, const provider::ToolResult& result) {
    const std::string_view said = result.content;
    if (call.name == "bash") {
        return gh_opened(arg(call, "command"), said);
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

std::vector<int> merges_asked(const provider::ToolCall& call, const provider::ToolResult& result) {
    static constexpr std::array<std::string_view, 8> kWithValue{
        "-b", "--body", "-F", "--body-file", "-t", "--subject", "-A", "--match-head-commit"};
    const auto exit = agent::bash_exit_code(result.content);
    std::vector<int> out;
    if (call.name != "bash" || !exit) {
        return out;
    }
    const auto line = arg(call, "command");
    const auto commands = commands_of(line);
    const LineExits exits(commands, *exit, printed_by(result.content));
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto words = words_of(commands[i].text);
        const auto args = told(words, "gh");
        if (exits.of(i) != 0 || !starts(args, {"pr", "merge"}) || names_repo(words) ||
            has_any(args, {"--disable-auto", "--help", "-h"})) {
            continue;
        }
        const auto named = operands(args.subspan(2), kWithValue);
        if (const auto n = named.empty() ? 0 : pr_number(named.front()); n > 0) {
            out.push_back(n);
        }
    }
    return out;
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

std::vector<std::string> dirs_worked_in(const provider::ToolCall& call) {
    const auto line = call.name == "bash" ? arg(call, "command") : std::string{};
    auto out = dirs_of(commands_of(line));
    std::ranges::sort(out);
    out.erase(std::ranges::unique(out).begin(), out.end());
    return out;
}

std::vector<std::string> dirs_checked_in(const provider::ToolCall& call) {
    const auto line = call.name == "bash" ? arg(call, "command") : std::string{};
    const auto commands = commands_of(line);
    const auto dirs = dirs_of(commands);
    std::vector<std::string> out;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        if (tools::is_heavy(commands[i].text, {}) && !std::ranges::contains(out, dirs[i])) {
            out.push_back(dirs[i]);
        }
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

// `cd app`, `rc=$?`, `echo "exit $rc"`: known not to, not guessed.
bool writes_nothing(std::string_view command) {
    static constexpr std::array<std::string_view, 11> kSilent{
        "cd", "set", "exit", "true", "echo", "printf", "cat", "head", "tail", "grep", "["};
    const auto words = words_of(command);
    const auto program = program_of(words);
    return command.find_first_of(">(`") == command.npos &&
           (program.empty() || std::ranges::contains(kSilent, program.front()));
}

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
                                   const provider::ToolResult& result,
                                   const std::function<std::string(const std::string&)>& shown) {
    const auto exit = agent::bash_exit_code(result.content);
    if (call.name != "bash" || !exit) {
        return {};
    }
    const auto line = arg(call, "command");
    const auto commands = commands_of(line);
    const LineExits exits(commands, *exit, printed_by(result.content));
    std::vector<CheckFact> out;
    const auto dirs = dirs_of(commands); // the same check elsewhere is another check
    // Behind a `cd` that failed it ran here, or not at all: the shell says so, if it may.
    bool lost = printed_by(result.content).contains(": cd: ");
    const auto in = [&shown](const std::string& place, const std::string& name) {
        const auto dir = shown ? shown(place) : place;
        return dir.empty() ? name : std::format("cd {} && {}", dir, name);
    };
    const auto tell =
        [&](std::string name, std::optional<int> end, std::span<const std::size_t> at) {
            // Whether [from, to) has nothing but these checks, what they are piped into, and
            // commands that write no file.
            const auto alone = [&](std::size_t from, std::size_t to) {
                return std::ranges::all_of(std::views::iota(from, to), [&](std::size_t i) {
                    return std::ranges::contains(at, i) ||
                           (i > 0 && commands[i - 1].then == Then::pipe) ||
                           writes_nothing(commands[i].text);
                });
            };
            CheckFact fact{.command = std::move(name), .exit = end};
            fact.first = alone(0, at.back());
            fact.last = alone(at.front(), commands.size());
            for (const auto i : at) {
                if (!std::ranges::contains(fact.dirs, dirs[i])) {
                    fact.dirs.push_back(dirs[i]);
                }
            }
            out.push_back(std::move(fact));
        };
    for (std::size_t i = 0; i < commands.size();) {
        struct Part {
            std::string name{};
            std::vector<std::size_t> at{}; // its checks on the line
        };

        struct Place {
            std::string dir{};
            Part passed{}; // what is known to have
            Part hidden{}; // whose end is not known
        };

        const auto [first, last] = exits.list_of(i);
        std::vector<Place> places;
        Part all; // when something failed, any part of it may have
        std::optional<int> red;
        const auto add = [](std::string& to, std::string_view what) {
            to += (to.empty() ? "" : " && ") + std::string{what};
        };
        for (; i < last; ++i) {
            const auto text = one_line(commands[i].text);
            const auto& where = dirs[i];
            const bool in_pipe = i > first && commands[i - 1].then == Then::pipe;
            const auto words = words_of(text);
            if (starts(program_of(words), {"cd"})) {
                lost = lost || text.contains('>');
                continue;
            }
            const bool heavy = tools::is_heavy(commands[i].text, {});
            if (!heavy && in_pipe) {
                continue;
            }
            const bool moved = places.empty() || places.back().dir != where;
            const auto name = heavy ? std::string{without_redirects(text)} : text;
            const auto there = moved ? in(where, name) : name;
            add(all.name, moved && !places.empty() && there == name ? "cd . && " + name : there);
            if (moved) {
                places.push_back({.dir = where});
            }
            if (!heavy) {
                continue;
            }
            const auto of = where.empty() || !lost ? exits.of(i) : std::nullopt;
            red = of.value_or(0) != 0 && !red ? of : red;
            auto& part = of ? places.back().passed : places.back().hidden;
            add(part.name, name);
            part.at.push_back(i);
            all.at.push_back(i);
        }
        if (red) {
            tell(all.name, red, all.at);
            continue;
        }
        for (const auto& place : places) {
            if (!place.passed.name.empty()) {
                tell(in(place.dir, place.passed.name), 0, place.passed.at);
            }
            if (!place.hidden.name.empty()) {
                tell(in(place.dir, place.hidden.name), std::nullopt, place.hidden.at);
            }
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
            line.summary += std::format("{}#{} {}",
                                        line.summary.empty() ? "" : " · ",
                                        pr.number,
                                        pr.merged ? "merged" : "opened");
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
    const auto* edits = app::edits(call) ? call.args.if_contains("edits") : nullptr;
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
