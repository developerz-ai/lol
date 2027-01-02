#include "lol/app/tool_facts.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/command_line.hpp"
#include "lol/app/pr_acts.hpp"
#include "lol/guards/shell.hpp"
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
         {"command", "path", "paths", "pattern", "query", "action", "tool", "role", "to"}) {
        if (const auto v = arg(call, key); !v.empty()) {
            return agent::opening(v, 120);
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

namespace {

// What a command runs as a shell script: the file as written, or the text itself (`bash -c '…'`).
struct ShellScript {
    std::string path{};
    std::string text{};
};

ShellScript script_of(std::span<const std::string> words) {
    words = program_of(words);
    if (words.empty()) {
        return {};
    }
    const auto name = std::string_view{words[0]}.substr(words[0].rfind('/') + 1);
    if (!std::ranges::contains(std::to_array<std::string_view>({"sh", "bash", "dash", "zsh"}),
                               name)) {
        return {.path = words[0].contains('/') ? words[0] : ""};
    }
    bool inline_text = false;
    for (const auto& word : words.subspan(1)) {
        if (word.starts_with('-') && !inline_text) {
            inline_text = has_flag({&word, 1}, 'c');
            continue;
        }
        return inline_text ? ShellScript{.text = word} : ShellScript{.path = word};
    }
    return {};
}

// The checks in a script, and what in it keeps their failure from its exit code. Only what is
// plain to see: a script that asks for `$?`, or decides by conditions, is taken at its word.
struct ScriptChecks {
    bool any = false;
    std::string hidden_by{};
};

// The option that has the program of a check end with 0 when it failed: `-i` of `make -i test`.
// Not make's `-k`, which goes on behind a failure and still ends with it. Empty: none.
std::string drops_failures(std::span<const std::string> words) {
    const auto program = program_of(words);
    if (program.empty()) {
        return {};
    }
    const auto name = std::string_view{program[0]}.substr(program[0].rfind('/') + 1);
    const bool make = name == "make" || name == "gmake";
    const auto drops = [make](std::string_view word) {
        if (!make) {
            return word == "-fn" || word == "--fail-never" ||
                   (word.starts_with("-Dmaven.test.failure.ignore") && !word.ends_with("=false"));
        }
        if (!word.starts_with('-') || word.starts_with("--")) {
            return word == "--ignore-errors";
        }
        // `-ki` too; behind a letter with a value all is that value: `-fci.mk`.
        return word.substr(0, word.find_first_of("CEfIjlOoW")).contains('i');
    };
    if (!make && name != "mvn" && name != "mvnw") {
        return {};
    }
    const auto options = program.subspan(1);
    const auto found = std::ranges::find_if(options, drops);
    return found == options.end() ? std::string{} : *found;
}

ScriptChecks checks_in_script(std::string_view text) {
    const auto commands = commands_of(text);
    const auto shebang = text.starts_with("#!") ? words_of(agent::first_line(text)) : Words{};
    bool errexit = has_flag(shebang, 'e');
    bool pipefail = false;
    bool straight = true;
    std::vector<Words> words;
    words.reserve(commands.size());
    for (const auto& command : commands) {
        const auto& w = words.emplace_back(words_of(command.text));
        if (starts(w, {"set"})) {
            errexit = errexit || has_flag(w, 'e');
            pipefail = pipefail || has_any(w, {"pipefail"});
        }
        straight = straight && !command.text.contains("()") &&
                   (w.empty() ||
                    !std::ranges::contains(std::to_array<std::string_view>(
                                               {"if", "while", "until", "for", "case", "function"}),
                                           w[0]));
    }
    const bool asks = text.contains("$?") || text.contains("PIPESTATUS");
    ScriptChecks out;
    for (std::size_t i = 0; i < commands.size() && out.hidden_by.empty(); ++i) {
        if (!tools::is_heavy(commands[i].text, {})) {
            continue;
        }
        out.any = true;
        if (!drops_failures(words[i]).empty()) {
            out.hidden_by = as_written(commands, i, i);
            continue;
        }
        auto end = i; // of its pipe
        while (end + 1 < commands.size() && commands[end].then == Then::pipe) {
            ++end;
        }
        const auto behind = end + 1 < commands.size() ? std::span<const std::string>{words[end + 1]}
                                                      : std::span<const std::string>{};
        const auto then = commands[end].then;
        if ((end > i && !pipefail && !asks) ||
            (then == Then::if_failed && !behind.empty() &&
             std::ranges::contains(std::to_array<std::string_view>({"true", ":", "echo", "printf"}),
                                   behind[0])) ||
            (then == Then::next && !behind.empty() && !errexit && straight && !asks)) {
            out.hidden_by = with_what_hides(commands, i, i);
        }
    }
    return out;
}

ScriptChecks
checks_in_script(const Command& command, std::string_view dir, const Scripts& scripts) {
    const auto script = script_of(words_of(command.text));
    if (!script.text.empty()) {
        return checks_in_script(script.text);
    }
    const auto file =
        script.path.empty() ? scripts.end() : scripts.find(after_cd(dir, script.path));
    return file == scripts.end() ? ScriptChecks{} : checks_in_script(file->second);
}

// `do make test` → `make test`: the check is the same one in a loop.
std::string_view past_keywords(std::string_view command) {
    static constexpr std::array<std::string_view, 9> kKeywords{
        "do ", "then ", "else ", "if ", "elif ", "while ", "until ", "{ ", "! "};
    for (;;) {
        const auto* const found = std::ranges::find_if(
            kKeywords, [command](std::string_view word) { return command.starts_with(word); });
        if (found == kKeywords.end()) {
            return command;
        }
        command.remove_prefix(found->size());
        command.remove_prefix(std::min(command.find_first_not_of(' '), command.size()));
    }
}

// A check that a `"$(…)"` of a command runs. commands_of() has that as a part of a word.
struct Inside {
    std::string name{};
    std::string dir{}; // seen from the one the command runs in
    std::optional<int> exit{};
    bool suite = false;
};

// Those of `command`, which ended with `exit`.
std::vector<Inside> checks_inside(std::string_view command, std::optional<int> exit) {
    std::vector<Inside> out;
    if (!command.contains('"') || (!command.contains("$(") && !command.contains('`'))) {
        return out;
    }
    std::string line;
    for (const auto& lines : guards::parse_commands(command).inside) {
        line += lines;
    }
    // `out="$(make test)"` ends as the check does, `echo "$(make test)"` as the echo.
    const auto all = words_of(command);
    const bool told = exit && program_of(all).empty();
    const auto commands = commands_of(line);
    const LineExits exits(commands, exit.value_or(0), {});
    const auto dirs = dirs_of(commands);
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto text = commands[i].text;
        const auto end = told ? exits.of(i) : std::nullopt;
        if (const auto weight = tools::weigh(text, {}); weight != tools::Weight::light) {
            out.push_back({.name = without_redirects(past_keywords(one_line(text))),
                           .dir = dirs[i],
                           .exit = end,
                           .suite = weight == tools::Weight::heavy});
        }
        for (auto& deeper : checks_inside(text, end)) {
            deeper.dir = after_cd(dirs[i], deeper.dir);
            out.push_back(std::move(deeper));
        }
    }
    return out;
}

bool is_check(const Command& command, std::string_view dir, const Scripts& scripts) {
    return tools::is_heavy(command.text, {}) || checks_in_script(command, dir, scripts).any ||
           !checks_inside(command.text, {}).empty();
}

} // namespace

std::vector<std::string> scripts_run(const provider::ToolCall& call) {
    const auto line = call.name == "bash" ? arg(call, "command") : std::string{};
    const auto commands = commands_of(line);
    const auto dirs = dirs_of(commands);
    std::vector<std::string> out;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        if (const auto script = script_of(words_of(commands[i].text)); !script.path.empty()) {
            out.push_back(after_cd(dirs[i], script.path));
        }
    }
    return out;
}

std::vector<std::string> dirs_checked_in(const provider::ToolCall& call, const Scripts& scripts) {
    const auto line = call.name == "bash" ? arg(call, "command") : std::string{};
    const auto commands = commands_of(line);
    const auto dirs = dirs_of(commands);
    std::vector<std::string> out;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        if (!std::ranges::contains(out, dirs[i]) && is_check(commands[i], dirs[i], scripts)) {
            out.push_back(dirs[i]);
        }
    }
    return out;
}

bool changes_something(const provider::ToolCall& call) {
    if (edits(call) || call.name == "pr_write") {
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
               starts(git, {"worktree", "add"}) || starts(gh, {"pr", "create"});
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

std::vector<EditFact> edited_files(const provider::ToolCall& call,
                                   const provider::ToolResult& result) {
    auto fact = edit_fact(call, result);
    if (!fact) {
        return {};
    }
    if (!fact->path.empty()) {
        return {std::move(*fact)};
    }
    std::vector<EditFact> out;
    const auto name = [&](std::string path) { // the lines go to the first
        out.push_back({.path = std::move(path),
                       .added = std::exchange(fact->added, 0),
                       .removed = std::exchange(fact->removed, 0)});
    };
    for (const auto part : std::views::split(printed_by(result.content), '\n')) {
        const std::string_view row(part); // `  src/a.cpp: 3`, then what was left out
        if (row.starts_with("  … and ")) {
            name(arg(call, "paths"));
        } else if (const auto colon = row.rfind(": "); row.starts_with("  ") && colon != row.npos) {
            name(std::string(row.substr(2, colon - 2)));
        }
    }
    return out;
}

bool on_a_page(std::string_view path) {
    static constexpr std::array<std::string_view, 24> kSeen{
        "astro", "blade.php", "cshtml", "css",    "ejs",  "erb",   "haml", "hbs",
        "htm",   "html",      "j2",     "jinja",  "jsx",  "less",  "pug",  "liquid",
        "razor", "sass",      "scss",   "svelte", "slim", "templ", "tsx",  "vue"};
    static constexpr std::array<std::string_view, 9> kElsewhere{
        "__tests__", "doc", "docs", "e2e", "fixtures", "spec", "test", "testdata", "tests"};
    bool served = false;
    for (auto rest = path; rest.contains('/');) {
        const auto dir = rest.substr(0, rest.find('/'));
        rest.remove_prefix(dir.size() + 1);
        if (std::ranges::contains(kElsewhere, dir)) {
            return false;
        }
        served = served || dir == "static" || dir == "public";
    }
    const auto name = path.substr(path.rfind('/') + 1); // npos + 1 = 0: all of it
    if (name.contains(".test.") || name.contains(".spec.") || name.contains(".stories.")) {
        return false;
    }
    const auto is = [name](std::string_view ending) {
        return name.size() > ending.size() && name.ends_with(ending) &&
               name[name.size() - ending.size() - 1] == '.';
    };
    return std::ranges::any_of(kSeen, is) || (served && is("js"));
}

namespace {

// `cd app`, `rc=$?`, `git commit -m "$(date)"`, `ls 2>/dev/null`: known not to, not guessed.
bool writes_nothing(std::string_view command) {
    const auto line = guards::parse_commands(command);
    const auto keeps = [](const Words& words) { return tools::changes_no_file(program_of(words)); };
    const auto writes = [](const guards::Redir& r) {
        const bool descriptor = r.target == "-" || number(r.target);
        return r.op.contains('>') && r.target != "/dev/null" && !(r.op == ">&" && descriptor);
    };
    return std::ranges::all_of(line.commands, keeps) &&
           std::ranges::none_of(line.redirects | std::views::join, writes) &&
           std::ranges::all_of(line.inside, [](const std::string& lines) {
               return lines.empty() || writes_nothing(lines);
           });
}

// Whether what `printed` has says that the program a check runs is not installed. The shell says so
// with a code of its own, 127, a launcher with any: `python3 -m pytest` with 1.
bool not_installed(std::string_view command, std::string_view printed) {
    static constexpr auto kSaid = std::to_array<std::string_view>(
        {"No module named ", "Command not found: ", "Failed to spawn: `", "no such command: `"});
    const auto words = words_of(command);
    const auto names = [&words](std::string_view rest) { // `pytest`, `'pytest'`, "`pytest`"
        const auto row = rest.substr(0, rest.find_first_of("`\n\r"));
        return std::ranges::contains(words, row);
    };
    return std::ranges::any_of(kSaid, [&](std::string_view said) {
        for (auto at = printed.find(said); at != printed.npos; at = printed.find(said, at + 1)) {
            if (names(printed.substr(at + said.size()))) {
                return true;
            }
        }
        return false;
    });
}

} // namespace

std::string without_redirects(std::string_view command) {
    for (;;) {
        command = command.substr(0, command.find_last_not_of(' ') + 1);
        const auto gap = command.rfind(' ');
        if (gap == command.npos) {
            return std::string{command};
        }
        const auto last = command.substr(gap + 1);
        if (last.find_first_of("'\"") != last.npos) {
            return std::string{command};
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
            return std::string{command};
        }
        command = rest.substr(0, rest.size() - before.size());
    }
}

std::vector<CheckFact> check_facts(const provider::ToolCall& call,
                                   const provider::ToolResult& result,
                                   const std::function<std::string(const std::string&)>& shown,
                                   const Scripts& scripts) {
    const auto exit = agent::bash_exit_code(result.content);
    if (call.name != "bash" || !exit) {
        return {};
    }
    const auto printed = printed_by(result.content);
    const auto line = arg(call, "command");
    const auto commands = commands_of(line);
    const LineExits exits(commands, *exit, printed);
    std::vector<CheckFact> out;
    const auto dirs = dirs_of(commands); // the same check elsewhere is another check
    // Behind a `cd` that failed it ran here, or not at all: the shell says so, if it may.
    bool lost = printed.contains(": cd: ");
    const auto in = [&shown](const std::string& place, const std::string& name) {
        const auto dir = shown ? shown(place) : place;
        return dir.empty() ? name : std::format("cd {} && {}", dir, name);
    };

    struct Part {
        std::string name{};
        std::vector<std::size_t> at{}; // its checks on the line
        std::string in_script{};       // what hides the end of one inside the script it runs
        bool suite = false;
    };

    const auto tell = [&](std::string name, std::optional<int> end, const Part& part) {
        const auto& at = part.at;
        // Whether [from, to) has nothing but these checks, what they are piped into, and
        // commands that write no file.
        const auto alone = [&](std::size_t from, std::size_t to) {
            return std::ranges::all_of(std::views::iota(from, to), [&](std::size_t i) {
                return std::ranges::contains(at, i) ||
                       (i > 0 && commands[i - 1].then == Then::pipe) ||
                       writes_nothing(commands[i].text);
            });
        };
        CheckFact fact{.command = std::move(name), .exit = end, .suite = part.suite};
        if (!end) {
            fact.hidden_by = part.in_script.empty()
                                 ? with_what_hides(commands, at.front(), at.back())
                                 : part.in_script;
        }
        fact.absent = end.value_or(0) != 0 && std::ranges::any_of(at, [&](std::size_t i) {
                          return not_installed(commands[i].text, printed);
                      });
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
            if (!exits.left_out(i)) {
                for (const auto& check : checks_inside(commands[i].text, exits.of(i))) {
                    tell(in(after_cd(where, check.dir), check.name),
                         check.exit,
                         {.at = {i}, .suite = check.suite});
                }
            }
            const auto words = words_of(text);
            if (starts(program_of(words), {"cd"})) {
                lost = lost || text.contains('>');
                continue;
            }
            auto script = checks_in_script(commands[i], where, scripts);
            if (script.hidden_by.empty()) {
                script.hidden_by = drops_failures(words);
            }
            const auto weight = tools::weigh(commands[i].text, {});
            const bool suite = script.any || weight == tools::Weight::heavy;
            const bool heavy = suite || weight == tools::Weight::small;
            if ((!heavy && in_pipe) || exits.left_out(i)) {
                continue;
            }
            const bool moved = places.empty() || places.back().dir != where;
            const auto name = heavy ? without_redirects(past_keywords(text)) : text;
            const auto there = moved ? in(where, name) : name;
            add(all.name, moved && !places.empty() && there == name ? "cd . && " + name : there);
            if (moved) {
                places.push_back({.dir = where});
            }
            if (!heavy) {
                continue;
            }
            auto of = where.empty() || !lost ? exits.of(i) : std::nullopt;
            red = of.value_or(0) != 0 && !red ? of : red;
            if (of == 0 && !script.hidden_by.empty()) {
                of.reset();
            } else {
                script.hidden_by.clear();
            }
            auto& part = of ? places.back().passed : places.back().hidden;
            add(part.name, name);
            part.at.push_back(i);
            part.in_script += part.in_script.empty() ? script.hidden_by : "";
            part.suite = part.suite || suite;
            all.suite = all.suite || suite;
            all.at.push_back(i);
        }
        if (red) {
            tell(all.name, red, all);
            continue;
        }
        for (const auto& place : places) {
            if (!place.passed.name.empty()) {
                tell(in(place.dir, place.passed.name), 0, place.passed);
            }
            if (!place.hidden.name.empty()) {
                tell(in(place.dir, place.hidden.name), std::nullopt, place.hidden);
            }
        }
    }
    return out;
}

std::optional<CheckFact> other_run(const provider::ToolCall& call,
                                   const provider::ToolResult& result,
                                   const std::function<std::string(const std::string&)>& shown,
                                   const Scripts& scripts) {
    const auto exit = agent::bash_exit_code(result.content);
    if (call.name != "bash" || !exit) {
        return std::nullopt;
    }
    const auto line = arg(call, "command");
    const auto commands = commands_of(line);
    const LineExits exits(commands, *exit, printed_by(result.content));
    const auto dirs = dirs_of(commands);
    for (auto i = commands.size(); i-- > 0;) {
        if (is_check(commands[i], dirs[i], scripts)) {
            return std::nullopt;
        }
        const auto words = words_of(commands[i].text);
        const auto program = program_of(words);
        if (program.empty() || exits.left_out(i) ||
            tools::proves_nothing(std::string_view{program[0]}.substr(program[0].rfind('/') + 1))) {
            continue;
        }
        constexpr int kReaderLeft = 128 + 13; // SIGPIPE, of `./gen | head`: no word on its own end
        const auto ended = exits.of(i);
        if (!ended || *ended == kReaderLeft) {
            return std::nullopt;
        }
        // Red, any command of its list may have been: all of them are its name.
        auto [first, last] = exits.list_of(i);
        if (*ended == 0) {
            first = i;
            last = i + 1;
        }
        while (first < i && starts(program_of(words_of(commands[first].text)), {"cd"})) {
            ++first; // it is in `dirs`
        }
        auto name = without_redirects(past_keywords(as_written(commands, first, last - 1)));
        const auto dir = shown ? shown(dirs[first]) : dirs[first];
        return CheckFact{.command =
                             dir.empty() ? std::move(name) : std::format("cd {} && {}", dir, name),
                         .exit = ended};
    }
    return std::nullopt;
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

// `#12 merged`, `o/r#3 opened`: what the call says it did to pull requests.
std::string pr_news(const provider::ToolCall& call, const provider::ToolResult& result) {
    std::string out;
    for (const auto& act : pr_acts(call, result)) {
        if (act.sure && act.number > 0) {
            out += std::format("{}{}#{} {}",
                               out.empty() ? "" : " · ",
                               act.named ? act.repo : "",
                               act.number,
                               act.did == PrAct::Did::merged ? "merged" : "opened");
        }
    }
    return out;
}

} // namespace

ui::ToolLine tool_line_of(const provider::ToolCall& call, const provider::ToolResult& result) {
    const auto red = hidden_red(call, result);
    ui::ToolLine line{.ok = !result.is_error && !red,
                      .name = call.name,
                      .summary = call_summary(call),
                      .output = result.content};
    auto prs = pr_news(call, result);
    std::string ran; // what cannot be taken back, however long the command around it is
    for (const auto& f :
         call.name == "bash" ? finals(arg(call, "command"), 0) : std::vector<Final>{}) {
        if (prs.empty() || !goes_with_pr(f.words)) {
            ran += (ran.empty() ? "" : "; ") + f.shown;
        }
    }
    if (!prs.empty()) {
        line.name = "PR";
        line.summary = std::move(prs);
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
           !pr_news(call, result).empty() || !final_commands(call).empty() ||
           hidden_red(call, result);
}

} // namespace lol::app
