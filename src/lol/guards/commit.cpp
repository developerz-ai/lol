// `git commit` and `git push` in a bash call: where the shell has to stop and ask lol first, and,
// once it asks, what such a command takes along (09 § What is committed was scanned).

#include "lol/guards/by_name.hpp"
#include "lol/guards/git.hpp"
#include "lol/guards/guards.hpp"
#include "lol/guards/push.hpp"
#include "lol/guards/shell.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

// The arguments of `git commit`, read as git reads them.
struct CommitArgs {
    CommitScope scope = CommitScope::staged;
    std::vector<std::size_t> message{}; // the words that hold text of the message
    std::string text{};
    Words files{}; // of -F
};

// -a/--all, a pathspec, -o/--only, -i/--include and --pathspec-from-file commit working-tree
// content, not only the index: those are `all` (the index and the working tree are both scanned).
CommitArgs commit_args(std::span<const std::string> args) {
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
    CommitArgs out;
    const auto take = [&out](char option, std::string_view value, std::size_t word) {
        if (option == 'm') {
            out.message.push_back(word);
            out.text.append(value).push_back('\n');
        } else if (option == 'F') {
            out.files.emplace_back(value);
        }
    };
    // The value of the option at `k`: the rest of its word, or the next one.
    const auto value = [&](char option, std::string_view rest, std::size_t& k) {
        if (!rest.empty() || k + 1 >= args.size()) {
            take(option, rest, k);
        } else {
            ++k;
            take(option, args[k], k);
        }
    };
    for (std::size_t k = 0; k < args.size(); ++k) {
        const std::string_view a = args[k];
        if (a == "--") {
            out.scope = k + 1 < args.size() ? CommitScope::all : out.scope; // pathspecs follow
            break;
        }
        const auto name = a.substr(0, a.find('='));
        if (std::ranges::contains(kLongValue, name)) {
            const char option = name == "--message" || name == "--trailer" ? 'm'
                                : name == "--file"                         ? 'F'
                                                                           : ' ';
            if (name.size() < a.size()) {
                take(option, a.substr(name.size() + 1), k);
            } else {
                value(option, {}, k);
            }
        } else if (a.starts_with("--")) {
            if (name == "--all" || name == "--only" || name == "--include" ||
                name == "--pathspec-from-file") {
                out.scope = CommitScope::all;
            }
        } else if (a.starts_with('-') && a.size() > 1) {
            for (std::size_t j = 1; j < a.size(); ++j) { // a cluster: -am, -m<text>
                if (std::string_view("aoi").contains(a[j])) {
                    out.scope = CommitScope::all;
                } else if (std::string_view("mFCct").contains(a[j])) {
                    value(a[j], a.substr(j + 1), k);
                    break;
                } else if (a[j] == 'u' || a[j] == 'S') {
                    break; // -u[mode], -S[key]: only an attached value
                }
            }
        } else {
            out.scope = CommitScope::all; // a pathspec
        }
    }
    return out;
}

// `$G`, `"$@"`, `"$(which git)"`: what it names, only the shell knows.
bool in_variable(std::string_view word) {
    return word.size() > 1 && word.starts_with('$') &&
           (!word.starts_with("$(") || word.ends_with(')'));
}

// Is there a `git commit` or a `git push` in `w` from word `from` on, or a `git $x` that may be
// one? Its words, `git` first.
std::span<const std::string> stop_in(std::span<const std::string> w, std::size_t from) {
    for (auto k = from; k < w.size(); ++k) {
        if (basename(w[k]) != "git") {
            continue;
        }
        const Words called(w.begin() + static_cast<std::ptrdiff_t>(k), w.end());
        const auto g = git_call(called, {});
        if (g && (g->sub == "commit" || g->sub == "push" || in_variable(g->sub))) {
            return w.subspan(k);
        }
    }
    return {};
}

using Names = std::set<std::string, std::less<>>;

// The names that the line itself gives a value: `V=1`, `export V=1`, `for V in`, `read V`.
Names names_set(const Parsed& parsed) {
    Names out;
    for (const auto& w : parsed.commands) {
        const auto i = command_index(w);
        const bool names = i < w.size() && (w[i] == "for" || w[i] == "read");
        for (std::size_t k = 0; k < w.size(); ++k) {
            if (is_assignment(w[k])) {
                out.insert(w[k].substr(0, w[k].find('=')));
            } else if (names && k > i) {
                out.insert(w[k]);
            }
        }
    }
    return out;
}

// Does the shell put anything into `text` but the variables that the line itself sets? `$(…)` and
// backticks paste what a program prints, or, more often, were meant as they stand: "fix `f()`".
bool pastes(std::string_view text, const Names& names) {
    if (text.contains('`') || text.contains("$(")) {
        return true;
    }
    for (auto at = text.find('$'); at != text.npos; at = text.find('$', at + 1)) {
        auto name = text.substr(at + 1);
        const bool braces = name.starts_with('{');
        name.remove_prefix(braces ? 1 : 0);
        const auto end = std::ranges::find_if_not(name, [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
        });
        const auto past = static_cast<std::size_t>(end - name.begin());
        if ((past > 0 && !names.contains(name.substr(0, past))) ||
            (braces && !name.substr(past).starts_with('}'))) {
            return true;
        }
    }
    return false;
}

// Why a commit must not have the message the line gives it: the shell fills it in, or it says what
// must not get out. Before the line runs, since a test suite may stand ahead of the commit; what
// only running it tells is read at the stop. Empty: none.
std::string message_refusal(const Parsed& parsed,
                            std::size_t at,
                            std::size_t first,
                            const Names& names,
                            const config::Scrubber* known) {
    const std::span words(parsed.commands[at]);
    const auto said = commit_args(words.subspan(first));
    for (const auto k : said.message) {
        const auto& word = words[first + k];
        if (parsed.expands[at][first + k] && pastes(word, names)) {
            constexpr std::size_t kShort = 200;
            const auto literal =
                word.size() > kShort || word.contains('\n') ? std::string("'…'") : shell_word(word);
            return std::format(
                "not run: the shell would fill in this commit message (`$(…)`, backticks, `${{…}}` "
                "or `$NAME`), so it would say something else, or local output, for good. In single "
                "quotes it stays as it is: {}. Many lines: `git commit -F - <<'EOF'`.",
                literal);
        }
    }
    const auto* const here = said.files.empty() ? nullptr : here_document(parsed, at);
    if (here != nullptr && here->expands && pastes(here->body, names)) {
        return "not run: the shell would fill in this commit message (`$(…)`, backticks, `${…}` or "
               "`$NAME`). With a quoted delimiter it stays as it is: `git commit -F - <<'EOF'`.";
    }
    const auto bad = scan_public_text(here == nullptr ? said.text : said.text + here->body, known);
    return bad ? std::format("not run: the commit message is public text; {}", *bad)
               : std::string();
}

// Programs that run the words they are given; `grep git commit` only reads them.
bool runs_its_words(std::string_view program) {
    static constexpr std::array<std::string_view, 19> kRunners{"xargs",
                                                               "heavy",
                                                               "find",
                                                               "nice",
                                                               "ionice",
                                                               "timeout",
                                                               "gtimeout",
                                                               "stdbuf",
                                                               "setsid",
                                                               "flock",
                                                               "parallel",
                                                               "chronic",
                                                               "unbuffer",
                                                               "strace",
                                                               "doas",
                                                               "watch",
                                                               "env",
                                                               "nohup",
                                                               "sudo"};
    return std::ranges::contains(kRunners, program);
}

// As a shell function's name, which it becomes: `git`, `/usr/bin/git`, `timeout`.
bool can_name(std::string_view word) {
    return !word.empty() && !word.starts_with('-') && std::ranges::all_of(word, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view("_./-").contains(c);
    });
}

// What find_stops finds: the stops, and the programs that may call git where a variable holds
// what they run (`G=git; $G push`, `run() { "$@"; }; run git push`). Once the shell has filled it
// in, the function by that name is what it calls.
struct Stops {
    GitStops sure{};
    std::vector<std::string> maybe{};
    std::string hidden{}; // GitStops::refusal if one of them is a commit or a push
};

std::string hides(std::string_view word) {
    return std::format("not run: lol reads what `git commit` takes and `git push` sends right "
                       "before they run, and `{}` hides them from it. Run plain `git …`.",
                       word);
}

// Goes past the functions that the stops are.
bool passes_by(std::string_view program) {
    return program == "command" || program == "builtin" || program == "exec";
}

// Does `w` run a commit or a push, by itself or through a program like `timeout`?
bool runs_stop(const Words& w) {
    const auto i = program_index(w);
    return i < w.size() && (basename(w[i]) == "git" || runs_its_words(basename(w[i]))) &&
           !stop_in(w, i).empty();
}

// `w` as it is when the shell finds git behind a variable or a `"$(…)"` that names its program.
Words as_git(Words w) {
    if (const auto k = command_index(w); k < w.size() && in_variable(w[k])) {
        w[k] = "git";
    }
    return w;
}

// Is command `at` what stands behind an unquoted `$(…)` that may be git: `$(which git) push`?
bool behind_git(const Parsed& parsed, std::size_t at) {
    Words w{"git"};
    w.insert(w.end(), parsed.commands[at].begin(), parsed.commands[at].end());
    return parsed.brackets[at].contains(')') && w.size() > 1 &&
           (w[1].starts_with('-') || w[1] == "commit" || w[1] == "push") && runs_stop(w);
}

// Is a function of the line that runs what it is given (`run() { command "$@"; }`) given a commit
// or a push?
bool hands_on_stop(const Parsed& parsed) {
    Runners runners;
    runners.learn(parsed);
    const auto hands_on = [&runners](const Words& w) {
        const auto called = std::span(w).subspan(command_index(w));
        const auto lines = runners.called(Words(called.begin(), called.end()));
        return std::ranges::any_of(lines, [](const std::string& line) {
            return std::ranges::any_of(simple_commands(line), runs_stop, as_git);
        });
    };
    for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
        if (behind_git(parsed, at)) {
            return true;
        }
    }
    return std::ranges::any_of(parsed.commands, hands_on) ||
           std::ranges::any_of(parsed.inside, [&](const std::string& line) {
               return std::ranges::any_of(simple_commands(line), hands_on);
           });
}

// `outer`: the variables of the line that `command` is a `"$(…)"` of.
void find_stops(std::string_view command,
                int depth,
                const Names& outer,
                const config::Scrubber* known,
                Stops& found) {
    auto& out = found.sure;
    constexpr int kDeepest = 3;
    const auto parsed = parse_commands(command);
    auto names = names_set(parsed);
    names.insert(outer.begin(), outer.end());
    for (std::size_t at = 0; at < parsed.commands.size() && out.refusal.empty(); ++at) {
        const auto& w = parsed.commands[at];
        if (!parsed.inside[at].empty() && depth < kDeepest) { // in a subshell, functions and all
            find_stops(parsed.inside[at], depth + 1, names, known, found);
        }
        if (behind_git(parsed, at)) {
            found.maybe.emplace_back("git");
            for (std::size_t p = 0; p < at; ++p) { // `command $(which git) push`
                const auto& before = parsed.commands[p];
                const auto k = parsed.cut[p] ? program_index(before) : before.size();
                if (k < before.size() && passes_by(before[k])) {
                    found.hidden = hides(before[k]);
                } else if (k < before.size() && runs_its_words(basename(before[k])) &&
                           can_name(before[k])) {
                    found.maybe.push_back(before[k]);
                }
            }
        }
        const auto i = program_index(w);
        if (i >= w.size() || !out.refusal.empty()) {
            continue;
        }
        const std::span words(w);
        const auto program = basename(w[i]);
        if (program == "eval" && depth < kDeepest) { // in this very shell
            find_stops(inner_line(parsed, at, i), depth + 1, {}, known, found);
            continue;
        }
        const bool passes = passes_by(program);
        const bool runner = passes || runs_its_words(program);
        for (auto k = i; k < (runner ? w.size() : i + 1); ++k) {
            const auto line = inner_line(parsed, at, k);
            if (line.empty() || depth == kDeepest) {
                continue;
            }
            Stops in_shell;
            find_stops(line, depth + 1, {}, known, in_shell);
            auto& inner = in_shell.sure;
            found.hidden = found.hidden.empty() ? std::move(in_shell.hidden) : found.hidden;
            const bool exports = basename(w[k]) == "bash" && program != "sudo";
            if (exports && !in_shell.maybe.empty()) {
                out.in_shells = true;
                std::ranges::move(in_shell.maybe, std::back_inserter(found.maybe));
            }
            if (inner.programs.empty() && inner.refusal.empty()) {
                continue;
            }
            const bool stops =
                exports && std::ranges::none_of(inner.programs, [](const std::string& name) {
                    return name.contains('/'); // no function to export
                });
            if (inner.refusal.empty() && !stops) {
                inner.refusal = std::format(
                    "not run: lol reads what `git commit` takes and `git push` sends right before "
                    "they run, and it cannot stop them inside another `{}`. Run that line itself, "
                    "without the shell around it.",
                    basename(w[k]));
            }
            out.refusal = std::move(inner.refusal);
            out.in_shells = true;
            std::ranges::move(inner.programs, std::back_inserter(out.programs));
        }
        const auto stop = program == "git" || runner ? stop_in(words, i) : words.first(0);
        const auto g = git_call(Words(stop.begin(), stop.end()), {});
        if (const auto k = command_index(w);
            (g && in_variable(g->sub)) || (!g && k < w.size() && in_variable(w[k]))) {
            if (!g && k == i) {
                found.maybe.emplace_back("git");
            } else if (passes || !can_name(w[i])) { // `command git $c` goes past every stop
                const Words called(w.begin() + static_cast<std::ptrdiff_t>(k), w.end());
                const bool stops = positional(g ? g->sub : w[k]) ? hands_on_stop(parsed)
                                                                 : g || runs_stop(as_git(called));
                if (stops) { // else it runs another program: `command -v $tool`
                    found.hidden = hides(w[i]);
                }
            } else if (runner || program == "git") {
                found.maybe.push_back(w[i]);
            }
            continue;
        }
        if (!g || !out.refusal.empty()) {
            continue;
        }
        if (passes || !can_name(w[i])) {
            out.refusal = hides(w[i]);
            continue;
        }
        out.programs.push_back(w[i]);
        if (g->sub == "commit") {
            out.refusal = message_refusal(parsed, at, w.size() - g->args.size(), names, known);
        }
    }
}

// What `find`, `xargs` or `parallel`, with these words before git's, puts others in for: `{}` and
// its like, and what stands behind the I of `-I%`, `-rI %` or `--replace=%` (-J on macOS).
Words placeholders(std::span<const std::string> words) {
    Words out{"{"};
    const bool options = basename(words.front()) != "find"; // it has `-iname`
    for (std::size_t k = 1; options && k < words.size(); ++k) {
        const std::string_view word = words[k];
        const bool spelled = word.starts_with("--r");
        const auto at = spelled ? word.find('=')
                        : word.starts_with('-') && !word.starts_with("--")
                            ? word.find_first_of("IiJ")
                            : word.npos;
        if (at == word.npos) {
            continue;
        }
        const auto next =
            !spelled && k + 1 < words.size() ? std::string_view(words[k + 1]) : std::string_view();
        const auto mark = at + 1 < word.size() ? word.substr(at + 1) : next;
        if (!mark.empty()) {
            out.emplace_back(mark);
        }
    }
    return out;
}

} // namespace

GitStops git_stops(std::string_view command, const config::Scrubber* known) {
    // A `$G` may be any of these.
    static constexpr std::array<std::string_view, 3> kPaths{
        "/usr/bin/git", "/usr/local/bin/git", "/opt/homebrew/bin/git"};
    Stops found;
    find_stops(command, 0, {}, known, found);
    auto& out = found.sure;
    const bool may_stop = command.contains("commit") || command.contains("push");
    if (may_stop && out.refusal.empty()) {
        out.refusal = std::move(found.hidden);
    }
    if (!found.maybe.empty() && may_stop) {
        if (!out.in_shells && std::ranges::contains(found.maybe, "git")) { // none to export
            out.programs.insert(out.programs.end(), kPaths.begin(), kPaths.end());
        }
        std::ranges::move(found.maybe, std::back_inserter(out.programs));
    }
    std::ranges::sort(out.programs);
    const auto same = std::ranges::unique(out.programs);
    out.programs.erase(same.begin(), same.end());
    return out;
}

GitAsk read_git(std::span<const std::string> words,
                const std::filesystem::path& cwd,
                std::string_view push_config) {
    GitAsk out;
    const auto stop = stop_in(words, 0);
    const auto g = git_call(Words(stop.begin(), stop.end()), cwd);
    if (!g) {
        return out;
    }
    out.git.assign(stop.begin(), stop.end() - static_cast<std::ptrdiff_t>(g->args.size()) - 1);
    // These add words, or fill in theirs, that nobody sees here: paths, or what is pushed.
    const auto before = words.first(words.size() - stop.size());
    std::ranges::copy_if(before, std::back_inserter(out.env), is_assignment);
    const auto filler = std::ranges::find_if(before, [](const std::string& word) {
        const auto name = basename(word);
        return name == "xargs" || name == "find" || name == "parallel";
    });
    const bool added = filler != before.end();
    // Only these know where git runs then, and with which variables.
    const auto taken =
        std::ranges::adjacent_find(before, [](const auto& program, const auto& word) {
            return word == "-execdir" ||
                   (basename(program) == "env" && word.starts_with('-') && word != "--");
        });
    // `find … -exec git -C {}`, `xargs -I% git -C %`: another word stands there when git runs.
    const auto marks = added ? placeholders(std::span(filler, before.end())) : Words();
    const bool filled =
        std::ranges::any_of(out.git | std::views::drop(1), [&marks](const auto& word) {
            return std::ranges::any_of(marks,
                                       [&word](const auto& mark) { return word.contains(mark); });
        });
    if (filled || taken != before.end()) {
        out.unseen = std::format(
            "stopped before git ran: lol cannot follow it through `{} {}`. Put `cd`, `export` or "
            "`unset` before a plain `git …` instead, in `( … )` to keep them to it, or in a loop "
            "for more than one place.",
            basename(filled ? *filler : taken[0]),
            filled ? out.git.at(1) : taken[1]);
        return out;
    }
    if (g->sub == "push") {
        auto push = as_configured(read_push(g->args), push_config);
        out.revs = added ? Words{"--branches", "--tags"} : pushed_revs(push);
        out.refusal = added ? unseen_refusal(push, basename(*filler)) : std::string();
        if (out.refusal.empty()) {
            out.refusal = push_refusal(push);
        }
        out.has = std::move(push.has);
        return out;
    }
    auto args = commit_args(g->args);
    out.scope = added ? CommitScope::all : args.scope;
    out.message = std::move(args.text);
    for (const auto& file : args.files) {
        if (file == "-" || file == "/dev/stdin") {
            out.reads_input = true;
        } else {
            out.files.push_back(g->dir / file);
        }
    }
    return out;
}

} // namespace lol::guards
