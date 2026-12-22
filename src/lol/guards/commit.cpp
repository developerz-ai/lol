// A `git commit` in a bash call: what it takes, whether it runs alone, what its message says.

#include "lol/guards/git.hpp"
#include "lol/guards/guards.hpp"
#include "lol/guards/shell.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

namespace {

// -a/--all, a pathspec, -o/--only, -i/--include and --pathspec-from-file commit working-tree
// content, not only the index: those are `all` (the index and the working tree are both scanned).
CommitScope scope_of(const GitCall& g) {
    // Long options whose value is the next word when it is not attached with '='.
    static constexpr std::array<std::string_view, 11> kLongValue{"--author",
                                                                 "--date",
                                                                 "--message",
                                                                 "--file",
                                                                 "--template",
                                                                 "--reuse-message",
                                                                 "--reedit-message",
                                                                 "--fixup",
                                                                 "--squash",
                                                                 "--trailer",
                                                                 "--cleanup"};
    auto scope = CommitScope::staged;
    for (std::size_t k = 0; k < g.args.size(); ++k) {
        const std::string_view a = g.args[k];
        if (a == "--") {
            if (k + 1 < g.args.size()) {
                scope = CommitScope::all; // pathspecs follow
            }
            break;
        }
        // options that commit named paths count like a pathspec (the final branch)
        const bool names_paths = a == "--all" || a == "--only" || a == "--include" ||
                                 a.starts_with("--pathspec-from-file");
        if (!names_paths && std::ranges::find(kLongValue, a) != kLongValue.end()) {
            ++k; // its value
        } else if (!names_paths && a.starts_with("--")) {
            continue;
        } else if (!names_paths && a.starts_with("-") && a.size() > 1) {
            const auto letters = a.substr(1);
            for (std::size_t j = 0; j < letters.size(); ++j) {
                const char c = letters[j];
                if (c == 'a' || c == 'o' || c == 'i') {
                    scope = CommitScope::all;
                }
                if (std::string_view("mFCct").contains(c)) {
                    if (j + 1 == letters.size()) {
                        ++k; // `-m msg`: the value is the next word
                    }
                    break; // `-mmsg`: the rest is this option's value
                }
                if (c == 'u') {
                    break; // -u[mode]: only an attached value
                }
            }
        } else {
            scope = CommitScope::all; // a pathspec, or an option that names paths
        }
    }
    return scope;
}

// A word the shell expands, given back so it still does: in double quotes.
std::string expanding_word(std::string_view w) {
    std::string out = "\"";
    for (const char c : w) {
        if (c == '"' || c == '\\' || c == '`') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

// Command `k` of `parsed` as one line of shell: its words, then its redirections.
std::string shell_line(const Parsed& parsed, std::size_t k) {
    std::string line;
    const auto& w = parsed.commands[k];
    for (std::size_t i = 0; i < w.size(); ++i) {
        line += line.empty() ? "" : " ";
        line += parsed.expands[k][i] ? expanding_word(w[i]) : shell_word(w[i]);
    }
    for (const auto& r : parsed.redirects[k]) {
        line += line.empty() ? "" : " ";
        line += r.fd >= 0 ? std::to_string(r.fd) : std::string();
        line += r.op;
        if (r.op == "<<" || r.op == "<<-") {
            line += (r.literal ? "'" + r.target + "'" : r.target) + "\n" + r.body;
        } else if (r.op == ">&" || r.op == "<&") {
            line += r.target; // a descriptor: `2>&1`
        } else {
            line += r.expands ? expanding_word(r.target) : shell_word(r.target);
        }
    }
    return line;
}

bool contains_commit(std::string_view text, int depth);

// A `git commit` the simple-command split cannot see as one: run through a shell (`bash -c`),
// `eval`, or another program (`xargs git commit`, `find … -exec git commit`).
bool hides_commit(const Words& w, int depth) {
    const auto i = command_index(w);
    if (i >= w.size()) {
        return false;
    }
    const auto cmd = basename(w[i]);
    if (cmd == "bash" || cmd == "sh" || cmd == "zsh") {
        for (auto k = i + 1; k + 1 < w.size(); ++k) {
            if (w[k] == "-c") {
                return contains_commit(w[k + 1], depth + 1);
            }
        }
    }
    if (cmd == "eval") {
        std::string joined;
        for (auto k = i + 1; k < w.size(); ++k) {
            joined += joined.empty() ? "" : " ";
            joined += w[k];
        }
        return contains_commit(joined, depth + 1);
    }
    // Programs that run the words they are given; `grep git commit` only reads them.
    static constexpr std::array<std::string_view, 15> kRunners{"xargs",
                                                               "find",
                                                               "nice",
                                                               "ionice",
                                                               "timeout",
                                                               "stdbuf",
                                                               "setsid",
                                                               "flock",
                                                               "parallel",
                                                               "chronic",
                                                               "unbuffer",
                                                               "strace",
                                                               "doas",
                                                               "chroot",
                                                               "watch"};
    if (std::ranges::find(kRunners, cmd) == kRunners.end()) {
        return false;
    }
    for (auto k = i + 1; k < w.size(); ++k) {
        if (basename(w[k]) == "git" &&
            std::ranges::find(w.begin() + static_cast<std::ptrdiff_t>(k) + 1, w.end(), "commit") !=
                w.end()) {
            return true;
        }
    }
    return false;
}

bool contains_commit(std::string_view text, int depth) {
    if (depth > 3) {
        return true; // nested this deep: never assumed harmless
    }
    return std::ranges::any_of(simple_commands(text), [depth](const Words& w) {
        const auto g = git_call(w, {});
        return (g && g->sub == "commit") || hides_commit(w, depth);
    });
}

// `GIT_DIR=…` and the like: git then reads another repository or index than the one lol scans.
bool points_git_elsewhere(const std::string& word) {
    return word.starts_with("GIT_DIR=") || word.starts_with("GIT_WORK_TREE=") ||
           word.starts_with("GIT_INDEX_FILE=");
}

// Does this step leave what the commit takes as it is? `git add` does not, and says so apart.
// `reads` can run twice with the same answer; what is only harmless (a branch made, a sleep) not.
enum class Step : std::uint8_t { reads, harmless, stages, unknown };

// Writes a file of its own beside what it does: `>`, `&>`, but not `>/dev/null` or `2>&1`.
bool writes_a_file(const std::vector<Redir>& redirects) {
    return std::ranges::any_of(redirects, [](const Redir& r) {
        return r.op.contains('>') && r.op != ">&" && (r.expands || r.target != "/dev/null");
    });
}

// A step before a commit: one that only reads, one that stages, or anything else (a build, a
// formatter, a script: they may write what the commit then takes). `ahead`: false for a step after
// it, whose own `>` changes nothing in it.
Step step_of(const Parsed& parsed, std::size_t k, bool ahead = true) {
    static constexpr std::array<std::string_view, 18> kReads{"echo",
                                                             "printf",
                                                             "true",
                                                             ":",
                                                             "test",
                                                             "[",
                                                             "[[",
                                                             "ls",
                                                             "pwd",
                                                             "date",
                                                             "head",
                                                             "tail",
                                                             "grep",
                                                             "rg",
                                                             "wc",
                                                             "which",
                                                             "diff",
                                                             "false"};
    static constexpr std::array<std::string_view, 6> kHarmless{
        "set", "export", "cat", "sleep", "exit", "]]"};
    static constexpr std::array<std::string_view, 15> kGitReads{"status",
                                                                "diff",
                                                                "log",
                                                                "show",
                                                                "rev-parse",
                                                                "ls-files",
                                                                "describe",
                                                                "blame",
                                                                "cat-file",
                                                                "merge-base",
                                                                "grep",
                                                                "shortlog",
                                                                "reflog",
                                                                "check-ignore",
                                                                "ls-tree"};
    static constexpr std::array<std::string_view, 6> kGitKeeps{
        "branch", "fetch", "remote", "config", "rm", "ls-remote"};
    Words w = parsed.commands[k];
    const bool condition = !w.empty() && w.front() == "if";
    if (condition) {
        w.erase(w.begin());
    }
    const auto i = command_index(w);
    if (ahead && writes_a_file(parsed.redirects[k])) {
        return Step::unknown;
    }
    // Run ahead of the scan as written, a step must stand by itself (not behind `if`, `then`, nor
    // be fed by a pipe or a here-document) and hold nothing the shell still has to work out.
    const bool fed = std::ranges::any_of(parsed.redirects[k],
                                         [](const Redir& r) { return r.op.starts_with("<<"); });
    const bool stands = !condition && !fed && (i == 0 || (i == 1 && w[0] == "!")) &&
                        (k == 0 || !parsed.pipes(k - 1)) && parsed.links[k] != Link::background &&
                        !std::ranges::contains(parsed.expands[k], true);
    const auto read = stands && !parsed.pipes(k) ? Step::reads : Step::harmless;
    const bool reads = i < w.size() && std::ranges::contains(kReads, std::string_view(w[i]));
    if (i >= w.size() || reads || std::ranges::contains(kHarmless, std::string_view(w[i]))) {
        return std::ranges::any_of(w, points_git_elsewhere) ? Step::unknown
               : reads                                      ? read
                                                            : Step::harmless;
    }
    const auto g = git_call(w, {});
    if (!g) {
        return Step::unknown;
    }
    const auto staged = i == 0 && stands ? Step::stages : Step::unknown;
    const auto has = [&g](std::string_view option) {
        return std::ranges::contains(g->args, option);
    };
    if (g->sub == "add") {
        const bool asks = has("-p") || has("--patch") || has("-i") || has("--interactive") ||
                          has("-e") || has("--edit");
        return asks ? Step::unknown : staged;
    }
    if (std::ranges::contains(kGitReads, std::string_view(g->sub))) {
        return read;
    }
    if (std::ranges::contains(kGitKeeps, std::string_view(g->sub))) {
        return Step::harmless;
    }
    // Unstages: part of what is committed, so run ahead of the scan too (`git add -A && git reset
    // .env`), but not where a second run would go back one commit more (`HEAD~1`).
    if (g->sub == "reset") {
        if (has("--hard") || has("--merge") || has("--keep") || has("-p") || has("--patch")) {
            return Step::unknown;
        }
        const bool relative = std::ranges::any_of(g->args, [](const std::string& a) {
            return a.find_first_of("~^@") != std::string::npos;
        });
        return relative || staged != Step::stages ? Step::harmless : staged;
    }
    if (g->sub == "restore") {
        const bool index_only =
            (has("--staged") || has("-S")) && !has("--worktree") && !has("-W") && !has("-p");
        return index_only ? staged : Step::unknown;
    }
    // A new branch at HEAD takes the index along.
    const bool branches = (g->sub == "switch" && (has("-c") || has("--create"))) ||
                          (g->sub == "checkout" && has("-b"));
    return branches && g->args.size() == 2 ? Step::harmless : Step::unknown;
}

// What must run before the scan, so that the index holds what the commit takes.
struct Lead {
    std::string stage{}; // the `git add` steps with the `cd`s and the conditions before them
    std::filesystem::path dir{};
    bool known = true;     // false: a step may change what is committed, or may not run at all
    bool dir_known = true; // false: nobody can say where the commit runs
    bool removes = false;  // `git rm`: the commit takes less than the index holds now
};

// The steps before command `at`. One that stages (or moves) must run whenever the commit does:
// `git diff --quiet && git add -A; git commit` stages or not, and run ahead it would stage what
// the shell leaves out.
Lead lead_of(const Parsed& parsed, std::size_t at, const std::filesystem::path& cwd) {
    Lead out{.dir = cwd};
    std::string conditions;   // reads whose success the next step hangs on
    bool conditional = false; // something before it in its list decides whether a step runs
    bool either = false;      // `||` stands before it in its list
    bool stages = false;
    for (std::size_t k = 0; k < at; ++k) {
        const auto before = k == 0 ? Link::next : parsed.links[k - 1];
        if (before == Link::next || before == Link::background) {
            conditions.clear();
            conditional = either = false;
        }
        either = either || before == Link::or_else;
        const auto& w = parsed.commands[k];
        const bool moves = literal_cd(w);
        const auto step = moves ? Step::harmless : step_of(parsed, k);
        const std::string source(parsed.sources[k]);
        out.known = out.known && step != Step::unknown;
        const auto g = git_call(w, {});
        out.removes = out.removes || (g && g->sub == "rm");
        if (!moves && step != Step::stages) {
            conditional = true;
            if (step == Step::reads && parsed.links[k] == Link::and_then) {
                conditions += source + " && ";
            }
            continue;
        }
        const bool with_the_commit =
            std::all_of(parsed.links.begin() + static_cast<std::ptrdiff_t>(k),
                        parsed.links.begin() + static_cast<std::ptrdiff_t>(at),
                        [](Link l) { return l == Link::and_then || l == Link::pipe; });
        if (either || (conditional && !with_the_commit) ||
            (moves && (parsed.pipes(k) || parsed.links[k] == Link::background))) {
            out.known = false;
            out.dir_known = out.dir_known && !moves;
        }
        if (moves) {
            const std::filesystem::path d(w[1]);
            out.dir = (d.is_absolute() ? d : out.dir / d).lexically_normal();
        }
        // `&&` whatever stood there: a step that fails must not pass for one that staged nothing.
        out.stage += (out.stage.empty() ? "" : " && ") + std::exchange(conditions, {}) + source;
        stages = stages || !moves;
    }
    if (!stages) {
        out.stage.clear();
    }
    return out;
}

// May command `k` send a commit away, or leave it where a look at HEAD does not find it? Only what
// is known to do neither says no.
bool may_publish(const Parsed& parsed, std::size_t k) {
    static constexpr std::array<std::string_view, 9> kGitStays{
        "add", "pull", "merge", "tag", "restore", "stash", "mv", "notes", "gc"};
    const auto& w = parsed.commands[k];
    const auto i = command_index(w);
    if (i >= w.size() || literal_cd(w)) {
        return false;
    }
    static constexpr std::array<std::string_view, 5> kEnds{"done", "fi", "}", "esac", "for"};
    if (std::ranges::contains(kEnds, std::string_view(w[i]))) {
        return false;
    }
    const auto g = git_call(w, {});
    if (g && std::ranges::contains(kGitStays, std::string_view(g->sub))) {
        // A rebase that stops at a conflict leaves HEAD without the commit.
        return g->sub == "pull" && std::ranges::any_of(g->args, [](const std::string& a) {
                   return a == "-r" || (a.starts_with("--rebase") && a != "--rebase=false");
               });
    }
    const auto step = step_of(parsed, k, false);
    return step != Step::reads && step != Step::harmless;
}

// Could lol look at the commit once it is made? Where it lands must be known, and nothing in the
// call may take it away first: a program lol does not know may push.
struct Look {
    bool can = false;
    bool but_for_the_rest = false; // it could, without what follows the commit
};

Look look_after(const Parsed& parsed, std::size_t at, const Lead& lead, bool looped) {
    static constexpr std::array<std::string_view, 11> kElsewhere{
        "cd", "pushd", "popd", "source", ".", "eval", "exec", "trap", "alias", "sudo", "su"};
    const auto& commands = parsed.commands;
    bool known = lead.dir_known &&
                 std::ranges::none_of(parsed.links, [](Link l) { return l == Link::background; });
    for (std::size_t k = 0; k < commands.size() && known; ++k) {
        const auto& w = commands[k];
        const auto i = command_index(w);
        const bool moves = i < w.size() && std::ranges::contains(kElsewhere, basename(w[i]));
        known = (!moves || (literal_cd(w) && !parsed.nested && !looped)) &&
                std::ranges::none_of(w, [](const std::string& word) {
                    return points_git_elsewhere(word) || word.starts_with("GIT_COMMITTER_DATE=");
                });
    }
    Look out;
    bool rest = false;
    for (std::size_t k = 0; k < commands.size(); ++k) {
        if (k != at && (k > at || looped) && may_publish(parsed, k)) {
            rest = true;
        }
    }
    out.can = known && !rest;
    out.but_for_the_rest = known && rest && !looped && !parsed.nested;
    return out;
}

bool opens_block(const Words& w) {
    static constexpr std::array<std::string_view, 16> kKeywords{"for",
                                                                "while",
                                                                "until",
                                                                "if",
                                                                "then",
                                                                "else",
                                                                "elif",
                                                                "fi",
                                                                "case",
                                                                "esac",
                                                                "do",
                                                                "done",
                                                                "{",
                                                                "}",
                                                                "select",
                                                                "function"};
    return !w.empty() && std::ranges::contains(kKeywords, std::string_view(w[0]));
}

// Loops, conditionals, pipes and subshells make a split unreliable.
bool plain_sequence(std::string_view command,
                    const Parsed& parsed,
                    std::span<const std::size_t> steps) {
    if (command.find_first_of("`(") != std::string_view::npos) {
        return false;
    }
    return std::ranges::none_of(steps, [&parsed](std::size_t k) {
        const auto& w = parsed.commands[k];
        return parsed.pipes(k) || (k > 0 && parsed.pipes(k - 1)) || opens_block(w);
    });
}

} // namespace

CommitScope commit_scope(std::string_view command) {
    auto scope = CommitScope::none;
    for (const auto& w : simple_commands(command)) {
        const auto g = git_call(w, {});
        if (!g || g->sub != "commit") {
            continue;
        }
        const auto this_scope = scope_of(*g);
        if (this_scope == CommitScope::all || scope == CommitScope::none) {
            scope = this_scope;
        }
    }
    return scope;
}

namespace {

struct CommitMessage {
    std::string text;
    bool expands = false; // the shell would expand something in it
    std::string unread;   // a -F file that could not be read, and why
};

// The message command `at` would record: its -m texts, its trailers and what -F names (a file, or
// `-` fed by a here-document). Paths and other arguments are not public text.
CommitMessage commit_message(const GitCall& g, const Parsed& parsed, std::size_t at) {
    CommitMessage out;
    const auto& flags = parsed.expands[at];
    const auto first = flags.size() - g.args.size(); // the args are the command's last words
    const auto add_file = [&](std::string_view name, bool expands) {
        if (name == "-") {
            const auto* const here = here_document(parsed, at);
            if (here == nullptr) {
                out.unread = "`-` is standard input, which lol can read only as a here-document";
                return;
            }
            out.text += here->body;
            out.expands = out.expands || here->expands;
            return;
        }
        const auto here = written_before(parsed, at, name);
        if (here.text) {
            out.text += *here.text;
            return;
        }
        if (here.here) {
            out.unread = std::format("the call writes {} first", name); // not the one there now
            return;
        }
        if (expands) {
            out.unread = std::format("{} is expanded by the shell", name);
            return;
        }
        std::filesystem::path p(name);
        if (name.starts_with("~/")) {
            // NOLINTNEXTLINE(concurrency-mt-unsafe): lol never calls setenv after startup
            const char* home = std::getenv("HOME");
            p = std::filesystem::path(home == nullptr ? "" : home) / name.substr(2);
        }
        auto text = tools::read_file(p.is_absolute() ? p : g.dir / p);
        if (!text) {
            out.unread = text.error();
            return;
        }
        out.text += *text + "\n";
    };
    for (std::size_t i = 0; i < g.args.size(); ++i) {
        const std::string_view a = g.args[i];
        if (a == "--") {
            break; // paths from here on
        }
        char option = 0;
        std::string_view value;
        bool next = false; // the value is the next word
        if (a.starts_with("--message=") || a.starts_with("--trailer=") ||
            a.starts_with("--file=")) {
            option = a[2] == 'f' ? 'F' : 'm';
            value = a.substr(a.find('=') + 1);
        } else if (a == "--message" || a == "--trailer" || a == "--file") {
            option = a[2] == 'f' ? 'F' : 'm';
            next = true;
        } else if (a.starts_with('-') && !a.starts_with("--")) {
            // A cluster (-am, -m<text>): the first option that takes a value ends it.
            const auto k = a.find_first_of("mFCctuS", 1);
            if (k != std::string_view::npos && (a[k] == 'm' || a[k] == 'F')) {
                option = a[k];
                value = a.substr(k + 1);
                next = value.empty();
            }
        }
        bool expands = flags[first + i];
        if (next && i + 1 < g.args.size()) {
            value = g.args[++i];
            expands = expands || flags[first + i];
        }
        if (option == 'm') {
            out.text += value;
            out.text += '\n';
            out.expands = out.expands || expands;
        } else if (option == 'F') {
            add_file(value, expands);
        }
    }
    return out;
}

} // namespace

CommitPlan commit_plan(std::string_view command, const std::filesystem::path& cwd) {
    static constexpr std::string_view kWhy =
        "not run: lol checks for secrets what `git commit` takes, and here it cannot tell where it "
        "runs or what may take it away before the check.";
    CommitPlan plan;
    const auto parsed = parse_commands(command);
    const auto& commands = parsed.commands;
    std::vector<std::size_t> commits;
    bool hidden = false;
    for (std::size_t k = 0; k < commands.size(); ++k) {
        const auto g = git_call(commands[k], {});
        if (g && g->sub == "commit") {
            commits.push_back(k);
        } else if (hides_commit(commands[k], 0)) {
            hidden = true;
        }
    }
    if (commits.empty() && !hidden) {
        return plan;
    }
    plan.scope = CommitScope::staged;
    if (hidden) {
        plan.refusal = std::format(
            "{} A commit run through another command (`bash -c`, `eval`, `xargs`, `-exec`) "
            "cannot be checked first: run `git commit …` directly, alone in its own bash call.",
            kWhy);
        return plan;
    }
    if (commits.size() > 1) {
        plan.refusal = std::format("{} Run each `git commit` in its own bash call.", kWhy);
        return plan;
    }
    const auto at = commits.front();
    const auto& commit = commands[at];
    // Best checked before it is made. What pipes into it, or comes before it in the call, may
    // change what it takes (an edit, a build): then it is checked right after, unless something in
    // the call could have pushed it by then.
    const bool looped = std::ranges::any_of(commands, [](const Words& w) {
        return !w.empty() && (w[0] == "for" || w[0] == "while" || w[0] == "until");
    });
    const bool fed = at > 0 && parsed.pipes(at - 1);
    auto lead = lead_of(parsed, at, cwd);
    const auto& dir = lead.dir;
    const bool plain = lead.known && !looped && !fed && !parsed.nested;
    const auto i = command_index(commit);
    const bool redirected = std::ranges::any_of(commit.begin(),
                                                commit.begin() + static_cast<std::ptrdiff_t>(i),
                                                points_git_elsewhere) ||
                            std::ranges::any_of(commit, [](const std::string& a) {
                                return a == "--git-dir" || a == "--work-tree" ||
                                       a.starts_with("--git-dir=") || a.starts_with("--work-tree=");
                            });
    if (redirected) {
        plan.refusal = std::format(
            "not run: this commit points git at another repository (--git-dir, --work-tree, "
            "GIT_DIR or GIT_INDEX_FILE), so lol cannot check it for secrets first. `cd` to that "
            "repository in one bash call, then run plain `git commit …` alone in the next.");
        return plan;
    }
    const auto g = git_call(commit, dir);
    if (!g) { // the commit was found as a git call above; fail closed if it no longer parses
        plan.refusal = "not run: lol could not read this git commit to check it for secrets. Run "
                       "`git commit …` alone in its own bash call.";
        return plan;
    }
    for (auto k = i + 1; k + g->args.size() + 1 < commit.size(); ++k) {
        if (commit[k - 1] == "-C" && parsed.expands[at][k]) {
            plan.refusal = std::format(
                "not run: only the shell knows which repository `git -C {}` means, so lol cannot "
                "check this commit for secrets. `cd` to it in one bash call, then run plain `git "
                "commit …` in the next.",
                commit[k]);
            return plan;
        }
    }
    plan.scope = scope_of(*g);
    plan.dir = g->dir;
    // The message is public text: a substitution in it pastes command output (local paths, env
    // values) into the history, and lol only sees the literal words before the shell runs.
    const auto message = commit_message(*g, parsed, at);
    if (message.expands) {
        plan.refusal = std::string(
            "not run: this commit has a shell substitution (`$(…)`, backticks, `${…}` or `$NAME`), "
            "which pastes local output into a public commit message. Write it literally in single "
            "quotes, `git commit -m '…'`, or for many lines `git commit -F - <<'EOF'`.");
        return plan;
    }
    const auto look = look_after(parsed, at, lead, looped);
    if (!message.unread.empty() && (plain || !look.can)) { // else it is read from the commit made
        plan.refusal =
            std::format("not run: the commit message is public text, and lol cannot check it: {}. "
                        "Pass `git commit -F` a literal path to a readable file.",
                        message.unread);
        return plan;
    }
    if (auto bad = scan_public_text(message.text)) {
        plan.refusal = std::format("not run: the commit message is public text; {}", *bad);
        return plan;
    }
    // Read before it is made, a new .env that `git rm --cached` takes out would be held against it.
    if (plain && !(lead.removes && look.can)) {
        plan.stage = std::move(lead.stage);
        return plan;
    }
    if (look.can) {
        plan.after = true;
        return plan;
    }
    // The rest as written, but for what joined it to the commit.
    const auto written = [](const char* from, const char* to) {
        constexpr std::string_view kJoins = " \t\n;&|";
        std::string_view part(from, static_cast<std::size_t>(to - from));
        part.remove_prefix(std::min(part.find_first_not_of(kJoins), part.size()));
        return std::string(part.substr(0, part.find_last_not_of(kJoins) + 1));
    };
    auto last = at; // of the commit's own pipeline: `git commit … | tail`
    while (last + 1 < commands.size() && parsed.pipes(last)) {
        ++last;
    }
    const auto end_of = [&parsed](std::size_t k) {
        return parsed.sources[k].data() + parsed.sources[k].size();
    };
    auto after = written(end_of(last), command.data() + command.size());
    if (!after.empty() && parsed.links[last] == Link::or_else) {
        after.insert(0, "only if that fails: ");
    }
    if (look.but_for_the_rest && !after.empty() && parsed.heredocs.empty() &&
        std::ranges::none_of(commands, opens_block)) {
        plan.refusal = std::format(
            "not run: what this `git commit` takes is known only once the call ran, and the rest "
            "of the call may push it before lol has checked it for secrets. Run these as two bash "
            "calls (the cwd carries over):\n  1. {}\n  2. {}",
            written(command.data(), end_of(last)),
            after);
        return plan;
    }
    const auto commit_line = shell_line(parsed, at);
    std::vector<std::size_t> steps;
    for (std::size_t k = 0; k < commands.size(); ++k) {
        if (k != at) {
            steps.push_back(k);
        }
    }
    if (!plain_sequence(command, parsed, steps)) {
        plan.refusal = std::format(
            "{} Run the other commands in separate bash calls (the cwd carries over between "
            "calls), and this alone:\n  {}",
            kWhy,
            commit_line);
        return plan;
    }
    const auto before = written(command.data(), parsed.sources[at].data());
    std::string list;
    int n = 0;
    auto step = [&](const std::string& line) { list += std::format("\n  {}. {}", ++n, line); };
    if (!before.empty()) {
        step(before);
    }
    step(commit_line);
    if (!after.empty()) {
        step(after);
    }
    plan.refusal = std::format(
        "{} Run these as separate bash calls, in order (the cwd carries over):{}", kWhy, list);
    return plan;
}

} // namespace lol::guards
