#include "lol/guards/guards.hpp"

#include "lol/config/scrub.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/walk.hpp"

#include <boost/regex.hpp>

#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <ranges>
#include <span>
#include <system_error>
#include <utility>

namespace lol::guards {

namespace {

using Words = std::vector<std::string>;

// ---- shell-ish tokenising ------------------------------------------------------------------
// The delimiter of a here-document opened at text[i] ("<<WORD", "<<-'WORD'"), and where it ends.
struct Heredoc {
    std::string delimiter;
    bool strip_tabs = false;
    bool literal = false; // a quoted delimiter: the shell expands nothing in the body
};

// Reads "<<[-]WORD" at text[i] (i points at the first '<'); advances i past WORD.
std::optional<Heredoc> heredoc_at(std::string_view text, std::size_t& i) {
    if (text.substr(i, 2) != "<<" || text.substr(i, 3) == "<<<") {
        return std::nullopt;
    }
    std::size_t j = i + 2;
    Heredoc h;
    if (j < text.size() && text[j] == '-') {
        h.strip_tabs = true;
        ++j;
    }
    while (j < text.size() && (text[j] == ' ' || text[j] == '\t')) {
        ++j;
    }
    char quote = 0;
    for (; j < text.size(); ++j) {
        const char c = text[j];
        if (quote != 0) {
            if (c == quote) {
                quote = 0;
            } else {
                h.delimiter.push_back(c);
            }
        } else if (c == '\'' || c == '"') {
            quote = c;
            h.literal = true;
        } else if (c == '\\') {
            h.literal = true;
            continue;
        } else if (std::string_view(" \t\n;&|<>()").contains(c)) {
            break;
        } else {
            h.delimiter.push_back(c);
        }
    }
    if (h.delimiter.empty()) {
        return std::nullopt;
    }
    i = j - 1;
    return h;
}

// Index just past the body of `h` that starts at text[from] (a line equal to the delimiter ends
// it; an unterminated body runs to the end, as in the shell).
std::size_t skip_heredoc_body(std::string_view text, std::size_t from, const Heredoc& h) {
    while (from < text.size()) {
        const auto nl = text.find('\n', from);
        auto line = text.substr(from, nl == std::string_view::npos ? text.npos : nl - from);
        if (h.strip_tabs) {
            while (line.starts_with('\t')) {
                line.remove_prefix(1);
            }
        }
        from = nl == std::string_view::npos ? text.size() : nl + 1;
        if (line == h.delimiter) {
            break;
        }
    }
    return from;
}

// True where an unquoted or double-quoted `$(…)`, `${…}`, `$name` or backtick starts.
bool expansion_at(std::string_view text, std::size_t i) {
    if (text[i] == '`') {
        return true;
    }
    if (text[i] != '$' || i + 1 >= text.size()) {
        return false;
    }
    const char next = text[i + 1];
    return next == '(' || next == '{' || next == '_' ||
           std::isalpha(static_cast<unsigned char>(next)) != 0;
}

// A redirection of a simple command: `2>&1`, `>/dev/null`, `&>log`, `< in`, `<<EOF`, `<<<word`.
// Operators, never words: `git commit -m x 2>&1` is a commit and nothing else.
struct Redir {
    int fd = -1;        // the number before the operator; -1: its default, -2: `&>` (out and err)
    std::string op;     // > >> >| >& < <> <& << <<- <<<
    std::string target; // the word after it (a here-document's delimiter)
    bool expands = false;
    std::string body{};   // a here-document's lines, its delimiter line included
    bool literal = false; // a here-document with a quoted delimiter
};

struct Parsed {
    std::vector<Words> commands;
    std::vector<std::vector<bool>>
        expands; // per word: the shell expands something in (or after) it
    std::vector<std::vector<Redir>> redirects; // per command
    std::vector<bool> pipes_on;   // per command: its output goes into the next one (`|`, `|&`)
    std::string heredocs;         // every here-document body, one after the other
    bool heredoc_expands = false; // one of them has an expansion and a bare delimiter
};

// Splits a command line into simple commands (at ; & | && || newlines, $( ) and backticks), each
// a list of words with quotes removed and its redirections apart. Here-document bodies are data,
// never commands. Not a shell parser: enough to see what a command runs, and where it writes.
Parsed parse_commands(std::string_view text) {
    Parsed out;
    Words words;
    std::string word;
    bool in_word = false;
    std::vector<bool> flags; // one per word
    bool expanding = false;  // the current word
    bool quoted = false;     // the current word has a quote or a backslash: never a fd number
    std::vector<Redir> redirs;
    std::optional<Redir> to; // an operator waiting for its word
    auto end_word = [&] {
        if (!in_word) {
            return;
        }
        if (to) {
            to->target = std::exchange(word, {});
            to->expands = std::exchange(expanding, false);
            redirs.push_back(std::move(*to));
            to.reset();
        } else {
            words.push_back(std::exchange(word, {}));
            flags.push_back(std::exchange(expanding, false));
        }
        in_word = false;
        quoted = false;
    };
    auto end_command = [&](bool pipe) {
        end_word();
        to.reset(); // `echo >;`: no word, no redirection
        if (!words.empty() || !redirs.empty()) {
            out.commands.push_back(std::exchange(words, {}));
            out.expands.push_back(std::exchange(flags, {}));
            out.redirects.push_back(std::exchange(redirs, {}));
            out.pipes_on.push_back(pipe);
        }
    };
    // A bare `$(…)` ends the command here: its output lands in the word before it.
    auto splice = [&] {
        end_word();
        if (!flags.empty()) {
            flags.back() = true;
        }
        end_command(false);
    };
    // An operator at text[i]: the word before it is its fd when it is a bare number (`2>`).
    auto redirect = [&](std::string op, std::size_t& i) {
        int fd = -1;
        if (in_word && !quoted && !expanding && !word.empty() && word.size() < 4 &&
            std::ranges::all_of(word, [](char c) { return c >= '0' && c <= '9'; })) {
            fd = std::stoi(word);
            word.clear();
            in_word = false;
        }
        end_word();
        i += op.size() - 1;
        to = Redir{.fd = op.starts_with('&') ? -2 : fd, .op = std::move(op), .target = {}};
    };
    char quote = 0;
    std::vector<Heredoc> pending; // opened on this line, their bodies start after the newline
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const auto at = [&](std::string_view s) { return text.substr(i, s.size()) == s; };
        // The two-character operator at text[i], else the one-character one.
        const auto longest = [&](std::initializer_list<std::string_view> two,
                                 std::string_view one) {
            const auto* hit = std::ranges::find_if(two, at);
            return std::string(hit == two.end() ? one : *hit);
        };
        if (quote == '\'') {
            if (c == '\'') {
                quote = 0;
            } else {
                word.push_back(c);
            }
            continue;
        }
        if (quote == '"') {
            if (c == '"') {
                quote = 0;
            } else if (c == '\\' && i + 1 < text.size()) {
                word.push_back(text[++i]);
            } else {
                expanding = expanding || expansion_at(text, i);
                word.push_back(c);
            }
            continue;
        }
        switch (c) {
        case '\'':
        case '"':
            quote = c;
            in_word = true;
            quoted = true;
            break;
        case '\\':
            if (i + 1 < text.size()) {
                const char next = text[++i];
                if (next != '\n') {
                    word.push_back(next);
                    in_word = true;
                    quoted = true;
                }
            }
            break;
        case ' ':
        case '\t':
            end_word();
            break;
        case '$':
            if (i + 1 < text.size() && text[i + 1] == '(') {
                ++i;
                splice();
            } else {
                expanding = expanding || expansion_at(text, i);
                word.push_back(c);
                in_word = true;
            }
            break;
        case '<':
            if (at("<(")) {
                ++i; // a process substitution: a command of its own
                splice();
            } else if (at("<<<")) {
                redirect("<<<", i); // a here-string: its word is data on this line
            } else if (auto h = heredoc_at(text, i)) {
                end_word();
                redirs.push_back(Redir{.fd = -1,
                                       .op = h->strip_tabs ? "<<-" : "<<",
                                       .target = h->delimiter,
                                       .expands = false,
                                       .body = {},
                                       .literal = h->literal});
                pending.push_back(std::move(*h));
            } else {
                redirect(longest({"<&", "<>"}, "<"), i);
            }
            break;
        case '>':
            if (at(">(")) {
                ++i;
                splice();
            } else {
                redirect(longest({">>", ">|", ">&"}, ">"), i);
            }
            break;
        case '\n': {
            end_command(false);
            for (const auto& h : pending) {
                const auto from = i + 1;
                i = skip_heredoc_body(text, from, h) - 1;
                const auto body = text.substr(std::min(from, text.size()), i + 1 - from);
                out.heredocs += body;
                // The first here-document of that delimiter still without a body is this one.
                for (auto& r : out.redirects | std::views::join) {
                    if ((r.op == "<<" || r.op == "<<-") && r.body.empty() &&
                        r.target == h.delimiter) {
                        r.body = std::string(body);
                        break;
                    }
                }
                for (std::size_t b = 0; !h.literal && b < body.size(); ++b) {
                    if (body[b] == '\\') {
                        ++b;
                    } else if (expansion_at(body, b)) {
                        out.heredoc_expands = true;
                    }
                }
            }
            pending.clear();
            break;
        }
        case '`':
            splice();
            break;
        case '&':
            if (at("&>>") || at("&>")) {
                redirect(at("&>>") ? "&>>" : "&>", i);
            } else {
                i += at("&&") ? 1UZ : 0UZ;
                end_command(false);
            }
            break;
        case '|':
            if (at("||")) {
                ++i;
                end_command(false);
            } else {
                i += at("|&") ? 1UZ : 0UZ;
                end_command(true);
            }
            break;
        case ';':
        case '(':
        case ')':
            end_command(false);
            break;
        default:
            word.push_back(c);
            in_word = true;
            break;
        }
    }
    end_command(false);
    return out;
}

std::vector<Words> simple_commands(std::string_view text) {
    return parse_commands(text).commands;
}

std::string_view basename(std::string_view w) {
    const auto slash = w.rfind('/');
    return slash == std::string_view::npos ? w : w.substr(slash + 1);
}

bool is_assignment(std::string_view w) {
    const auto eq = w.find('=');
    if (eq == std::string_view::npos || eq == 0) {
        return false;
    }
    return std::ranges::all_of(w.substr(0, eq), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    });
}

// Index of the word that is the command being run (skips keywords, env assignments, wrappers).
std::size_t command_index(const Words& w) {
    static constexpr std::array<std::string_view, 12> kSkip{
        "do", "then", "else", "elif", "{", "!", "time", "sudo", "exec", "command", "nohup", "env"};
    std::size_t i = 0;
    while (i < w.size() && (std::ranges::find(kSkip, w[i]) != kSkip.end() || is_assignment(w[i]))) {
        ++i;
    }
    return i;
}

struct GitCall {
    std::filesystem::path dir; // after -C
    std::string sub;
    Words args;
};

std::optional<GitCall> git_call(const Words& w, const std::filesystem::path& cwd) {
    auto i = command_index(w);
    if (i >= w.size() || basename(w[i]) != "git") {
        return std::nullopt;
    }
    GitCall g{.dir = cwd, .sub = {}, .args = {}};
    for (++i; i < w.size(); ++i) {
        const auto& a = w[i];
        if (a == "-C" && i + 1 < w.size()) {
            const std::filesystem::path d(w[++i]);
            g.dir = (d.is_absolute() ? d : g.dir / d).lexically_normal();
        } else if ((a == "-c" || a == "--git-dir" || a == "--work-tree" || a == "--namespace") &&
                   i + 1 < w.size()) {
            ++i;
        } else if (a.starts_with("-")) {
            continue; // --no-pager, -P, --git-dir=…
        } else {
            g.sub = a;
            g.args.assign(w.begin() + static_cast<std::ptrdiff_t>(i) + 1, w.end());
            return g;
        }
    }
    return std::nullopt;
}

bool under(const std::filesystem::path& p, const std::filesystem::path& dir) {
    auto pi = p.begin();
    for (auto di = dir.begin(); di != dir.end(); ++di, ++pi) {
        if (di->empty()) {
            break; // trailing slash
        }
        if (pi == p.end() || *pi != *di) {
            return false;
        }
    }
    return true;
}

// A word as the shell reads it back: bare when safe, else single-quoted.
std::string shell_word(std::string_view w) {
    const bool safe = !w.empty() && std::ranges::all_of(w, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view("_./:=@%+,-").contains(c);
    });
    if (safe) {
        return std::string(w);
    }
    std::string out = "'";
    for (const char c : w) {
        out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    }
    return out + "'";
}

std::optional<Redirect> check_worktree(const GitCall& g, const Where& where) {
    if (g.sub != "worktree" || g.args.empty() || g.args.front() != "add" ||
        where.repo_root.empty()) {
        return std::nullopt;
    }
    static constexpr std::array<std::string_view, 3> kWithValue{"-b", "-B", "--reason"};
    std::optional<std::size_t> path_at;
    for (std::size_t i = 1; i < g.args.size(); ++i) {
        const auto& a = g.args[i];
        if (std::ranges::find(kWithValue, a) != kWithValue.end() && i + 1 < g.args.size()) {
            ++i;
        } else if (!a.starts_with("-") && !path_at) {
            path_at = i;
        }
    }
    if (!path_at) {
        return std::nullopt; // git itself reports the missing path
    }
    std::filesystem::path p(g.args[*path_at]);
    p = (p.is_absolute() ? p : g.dir / p).lexically_normal();
    // The repository this runs in (after -C). Another repository's own layout is its business:
    // lol only knows where this one keeps its worktrees.
    if (!under(g.dir, where.repo_root)) {
        return std::nullopt;
    }
    const auto home = (where.repo_root / ".claude" / "worktrees").lexically_normal();
    if (under(p, home) && p != home) {
        return std::nullopt;
    }
    const auto name = p.filename().empty() ? std::string("work") : p.filename().string();
    // The same call with only the destination moved: the repository (-C), start point, -b/-B and
    // flags are kept, every word re-quoted, the destination absolute.
    std::string suggestion = "git";
    auto append = [&suggestion](std::string_view w) { suggestion += " " + shell_word(w); };
    if (g.dir != where.cwd.lexically_normal()) {
        append("-C");
        append(g.dir.string());
    }
    append("worktree");
    append("add");
    // The destination first (git takes options after it), then every other word in order.
    append((home / name).string());
    for (std::size_t i = 1; i < g.args.size(); ++i) {
        if (i != *path_at) {
            append(g.args[i]);
        }
    }
    return Redirect{std::format(
        "refused: worktrees live under {}/ (sibling or elsewhere checkouts are never cleaned up). "
        "Run instead: {}",
        home.string(),
        suggestion)};
}

std::optional<Redirect> check_stash(const GitCall& g) {
    // Reading the stack takes nothing from it.
    if (g.sub != "stash" ||
        (!g.args.empty() && (g.args.front() == "list" || g.args.front() == "show"))) {
        return std::nullopt;
    }
    return Redirect{
        "refused: git stash is one global stack shared by every agent in this checkout; another "
        "agent's pop would take your changes. Commit them on a branch (or use a worktree under "
        ".claude/worktrees/ for a second branch) instead."};
}

// A checkout's own git dir (a worktree's is not the repo's); empty when there is none to find.
std::filesystem::path git_dir(const std::filesystem::path& root) {
    auto git = root / ".git";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(git, ec)) {
        return git;
    }
    auto f = tools::read_file(git);
    if (!f || !f->starts_with("gitdir:")) {
        return {};
    }
    std::string d = f->substr(7);
    std::erase_if(d, [](char c) { return c == '\n' || c == '\r'; });
    const auto first = d.find_first_not_of(' ');
    const std::filesystem::path gd(first == std::string::npos ? std::string() : d.substr(first));
    return gd.is_absolute() ? gd : root / gd;
}

std::string read_head_branch(const std::filesystem::path& repo_root) {
    if (repo_root.empty()) {
        return {};
    }
    const auto git = git_dir(repo_root);
    if (git.empty()) {
        return {};
    }
    auto head = tools::read_file(git / "HEAD");
    if (!head) {
        return {};
    }
    constexpr std::string_view kRef = "ref: refs/heads/";
    if (!head->starts_with(kRef)) {
        return {};
    }
    auto b = head->substr(kRef.size());
    while (!b.empty() && (b.back() == '\n' || b.back() == '\r' || b.back() == ' ')) {
        b.pop_back();
    }
    return b;
}

bool default_branch(std::string_view b) {
    return b == "main" || b == "master";
}

// The checkout `dir` is in: the nearest directory up from it that holds `.git`.
std::filesystem::path checkout_of(std::filesystem::path dir) {
    std::error_code ec;
    while (!dir.empty() && !std::filesystem::exists(dir / ".git", ec)) {
        if (!dir.has_relative_path()) {
            return {};
        }
        dir = dir.parent_path();
    }
    return dir;
}

std::optional<Redirect> check_push(const GitCall& g, const Where& where) {
    if (g.sub != "push") {
        return std::nullopt;
    }
    bool deleting = false; // -d, --delete: every ref named goes
    bool force_flag = false;
    bool every_branch = false; // --all, --branches, --mirror: local main is pushed too
    bool mirror = false;
    Words positional;
    for (std::size_t i = 0; i < g.args.size(); ++i) {
        const auto& a = g.args[i];
        if (a == "--force" || a.starts_with("--force-with-lease") || a == "--force-if-includes") {
            force_flag = force_flag || a != "--force-if-includes";
        } else if ((a == "-o" || a == "--push-option" || a == "--repo" || a == "--receive-pack" ||
                    a == "--exec") &&
                   i + 1 < g.args.size()) {
            ++i;
        } else if (a == "--delete" || a == "-d") {
            deleting = true;
        } else if (a == "--all" || a == "--branches" || a == "--mirror") {
            every_branch = true;
            mirror = mirror || a == "--mirror";
        } else if (a.starts_with("--")) {
            continue;
        } else if (a.starts_with("-") && a.size() > 1) {
            const auto letters = std::string_view(a).substr(1);
            if (std::ranges::all_of(
                    letters,
                    [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; }) &&
                letters.contains('f')) {
                force_flag = true;
            }
        } else {
            positional.push_back(a);
        }
    }
    // HEAD of the checkout the command runs in: a worktree's branch is not the main checkout's.
    const auto here = checkout_of(g.dir);
    const auto current = read_head_branch(here.empty() ? where.repo_root : here);
    auto target_of = [&current](std::string_view spec) {
        const auto colon = spec.find(':');
        std::string_view t = colon == std::string_view::npos ? spec : spec.substr(colon + 1);
        if (t.starts_with("refs/heads/")) {
            t.remove_prefix(11);
        }
        return t == "HEAD" ? current : std::string(t);
    };
    for (std::size_t i = 1; i < positional.size(); ++i) {
        const std::string_view spec = positional[i];
        if ((deleting || spec.starts_with(':')) && default_branch(target_of(spec))) {
            return Redirect{std::format(
                "refused: this push deletes {} on the remote, the shared default branch. Delete "
                "a feature branch by name; the default branch stays.",
                target_of(spec))};
        }
    }
    std::vector<std::string> forced_targets;
    if (mirror || (force_flag && every_branch)) {
        // --mirror force-updates and deletes remote refs by design, -f or not; --all/--branches
        // with -f push every local branch, the default included
        forced_targets.emplace_back("main");
    } else if (positional.size() <= 1) {
        if (force_flag) {
            forced_targets.push_back(current);
        }
    } else {
        for (std::size_t i = 1; i < positional.size(); ++i) {
            std::string_view spec = positional[i];
            const bool plus = spec.starts_with('+');
            if (plus) {
                spec.remove_prefix(1);
            }
            if (force_flag || plus) {
                forced_targets.push_back(target_of(spec));
            }
        }
    }
    for (const auto& t : forced_targets) {
        if (default_branch(t)) {
            return Redirect{std::format(
                "refused: force-push to {} rewrites the shared default branch. Push your work to a "
                "feature branch and open a PR; if history must change, revert with a new commit.",
                t)};
        }
    }
    return std::nullopt;
}

// A poll loop in the foreground: `while …; do sleep N; done`, `watch`. In the background it waits
// for nobody, and a `for` over a list given in full ends by itself.
std::optional<Redirect> check_poll(const Parsed& parsed, bool background) {
    static constexpr std::string_view kAdvice =
        "refused: a poll loop burns turns and tokens. Run the command you wait for with "
        "until:\"<regex>\" (the call returns at the first line that matches; the command keeps "
        "running), or with background:true (lol wakes you when it exits). A readiness check "
        "retries by itself: `curl --retry 30 --retry-connrefused <url>`. A `for` over a list "
        "written out (`for i in 1 2 3`) may sleep.";
    if (background) {
        return std::nullopt;
    }
    enum class Loop : std::uint8_t { quiet, sleeps, bounded };
    std::vector<Loop> loops; // one per open loop
    for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
        const auto& w = parsed.commands[at];
        const auto i = command_index(w);
        if (i < w.size() && basename(w[i]) == "watch") {
            return Redirect{std::string(kAdvice)};
        }
        // Only the word in command position counts (behind do/then/!/env…): `echo for sleep done`
        // is an echo, not a loop.
        if (i >= w.size()) {
            continue;
        }
        const auto& word = w[i];
        if (word == "for") {
            // `for x in a b c`: no word after `in` comes from a command (`$(seq …)`, `$n`).
            const auto in = std::ranges::find(w, "in");
            const auto from = static_cast<std::size_t>(in - w.begin()) + 1;
            const bool listed =
                in != w.end() && from < w.size() &&
                std::ranges::none_of(std::views::iota(from - 1, w.size()), [&](std::size_t k) {
                    return parsed.expands[at][k] || w[k].find_first_of("$`") != std::string::npos;
                });
            loops.push_back(listed ? Loop::bounded : Loop::quiet);
        } else if (word == "while" || word == "until") {
            // `while sleep 5; do …`: the condition itself is the sleep
            loops.push_back(i + 1 < w.size() && basename(w[i + 1]) == "sleep" ? Loop::sleeps
                                                                              : Loop::quiet);
        } else if (!loops.empty() && basename(word) == "sleep" && loops.back() == Loop::quiet) {
            loops.back() = Loop::sleeps;
        } else if (!loops.empty() && word == "done") {
            if (loops.back() == Loop::sleeps) {
                return Redirect{std::string(kAdvice)};
            }
            loops.pop_back();
        }
    }
    return std::nullopt;
}

// `gh pr create` runs when nothing in it is shell-expanded: a literal title, the body from a file
// lol reads and checks first. Never --fill: it publishes commit messages lol never read (the
// user's own, made before the run). Where the pr tools are off (an Enterprise host, a remote not
// named origin), this is the way to open a PR.
std::optional<Redirect>
pr_create(const Parsed& parsed, std::size_t at, const Where& where, bool text_expands) {
    static constexpr std::string_view kHow =
        "Use pr_write {action: \"create\", title, body}, or where the pr tools are off: write the "
        "body with the write tool (under tmp/lol/), then `gh pr create --title '<literal>' "
        "--body-file <that file>`";
    const auto& w = parsed.commands[at];
    std::optional<std::string> body_file;
    bool inline_body = false;
    std::string title;
    for (std::size_t k = command_index(w) + 3; k < w.size(); ++k) {
        const std::string_view a = w[k];
        const auto value = [&](std::string_view flag) -> std::optional<std::string> {
            if (a == flag && k + 1 < w.size()) {
                return w[++k];
            }
            if (a.starts_with(std::string(flag) + "=")) {
                return std::string(a.substr(flag.size() + 1));
            }
            if (flag.size() == 2 && a.starts_with(flag) && a.size() > 2) {
                return std::string(a.substr(2));
            }
            return std::nullopt;
        };
        if (auto f = value("--body-file")) {
            body_file = f;
        } else if (auto f2 = value("-F")) {
            body_file = f2;
        } else if (auto t = value("--title")) {
            title = *t;
        } else if (auto t2 = value("-t")) {
            title = *t2;
        } else if (value("--body") || value("-b") || a.starts_with("--fill") || a == "-f") {
            inline_body = true; // text lol does not see: the shell's, or the commits'
        }
    }
    if (text_expands || inline_body || !body_file || body_file == "-" || title.empty()) {
        return Redirect{std::format(
            "not run: `gh pr create` with inline, shell-expanded or --fill text puts what lol "
            "never read into a public PR. {}.",
            kHow)};
    }
    std::string text = title + "\n";
    if (body_file) {
        const std::filesystem::path p(*body_file);
        auto read = tools::read_file(p.is_absolute() ? p : where.cwd / p);
        if (!read) {
            return Redirect{std::format("not run: the PR body is public text and lol could not "
                                        "read {} to check it: {}. {}.",
                                        *body_file,
                                        read.error(),
                                        kHow)};
        }
        text += *read;
    }
    if (auto bad = scan_public_text(text)) {
        return Redirect{std::format("not run: the PR text is public; {}", *bad)};
    }
    return std::nullopt;
}

// GitHub text written through a shell: `gh pr create --body "…$(…)…"` expands substitutions and
// variables inside double quotes, so command output (local paths, env values) lands in a public
// PR. pr_write takes the text as a tool argument, which no shell ever sees, and scans it first.
std::optional<Redirect> check_gh(const Parsed& parsed, std::size_t at, const Where& where) {
    const auto& w = parsed.commands[at];
    const auto& expands = parsed.expands[at];
    const auto i = command_index(w);
    if (i + 2 >= w.size() || basename(w[i]) != "gh") {
        return std::nullopt;
    }
    const std::string_view noun = w[i + 1];
    const std::string_view verb = w[i + 2];
    const auto rest = std::span(w).subspan(i + 3);
    // `--flag value`, `--flag=value`, `-f value` or `-fvalue`.
    const auto is = [](std::string_view word, std::string_view flag) {
        return word == flag || word.starts_with(std::string(flag) + "=") ||
               (flag.size() == 2 && word.starts_with(flag));
    };
    const auto has = [&](std::string_view flag) {
        return std::ranges::any_of(rest, [&](const std::string& a) { return is(a, flag); });
    };
    // The shell would expand something inside a title or body given on the command line.
    const auto text_expands = [&] {
        for (std::size_t k = i + 3; k < w.size(); ++k) {
            for (const std::string_view flag : {"--title", "-t", "--body", "-b"}) {
                if (is(w[k], flag) &&
                    (expands[k] || (w[k] == flag && k + 1 < w.size() && expands[k + 1]))) {
                    return true;
                }
            }
        }
        return false;
    }();
    const bool inline_body = has("--body") || has("-b");
    // `-` is a file only as a here-document the shell leaves alone: any other standard input
    // (`<<<`, `<`, a pipe) is text lol never sees.
    const bool from_stdin = std::ranges::any_of(rest, [](const std::string& a) {
        return a == "-" || a == "-F-" || a == "-F=-" || a == "--body-file=-";
    });
    const bool from_file = (has("--body-file") || has("-F")) &&
                           (!from_stdin || (!parsed.heredocs.empty() && !parsed.heredoc_expands));
    const bool unseen_body = from_stdin && !from_file;
    if (noun == "pr" && verb == "create") {
        if (auto refused = pr_create(parsed, at, where, text_expands)) {
            return refused;
        }
        return std::nullopt;
    }
    // Labels, reviewers, a literal title: no tool does these, and no output can leak through them.
    if ((noun == "pr" || noun == "issue") && verb == "edit" &&
        (inline_body || text_expands || unseen_body)) {
        return Redirect{std::format(
            "not run: `gh {} edit` with inline text expands `$(…)`, backticks and variables into a "
            "public page. Write the body with the write tool (under tmp/lol/), then run `gh {} "
            "edit … --body-file <that file>`; give a title in single quotes.",
            noun,
            noun)};
    }
    if (noun == "pr" && (inline_body || unseen_body || (verb == "comment" && !from_file)) &&
        (verb == "comment" || verb == "review")) {
        return Redirect{std::format(
            "not run: `gh pr {}` puts shell-expanded text into a public PR. Answer review threads "
            "with pr_write {{action: \"reply\", replies: [{{thread_id, body}}]}}: no shell touches "
            "the text, and lol checks it before posting. Where the pr tools are off, write it with "
            "the write tool (under tmp/lol/) and pass `--body-file <that file>`.",
            verb)};
    }
    if (noun == "issue" && (verb == "create" || verb == "comment") &&
        (!from_file || text_expands)) {
        return Redirect{std::format(
            "not run: `gh issue {}` with inline text expands `$(…)`, backticks and variables into "
            "a public issue. Write the text with the write tool (under tmp/lol/), then run `gh "
            "issue {} … --body-file <that file>`, with any title in single quotes.",
            verb,
            verb)};
    }
    if (noun == "api") {
        for (std::size_t k = i + 2; k + 1 < w.size(); ++k) {
            const std::string_view f = w[k];
            if ((f == "-f" || f == "-F" || f == "--field" || f == "--raw-field") &&
                w[k + 1].starts_with("body=")) {
                return Redirect{std::string(
                    "not run: `gh api … -f body=` posts shell-expanded text to GitHub. Reply to a "
                    "review thread with pr_write {action: \"reply\", replies: [{thread_id, "
                    "body}]}; open a PR with pr_write {action: \"create\"}.")};
            }
        }
    }
    return std::nullopt;
}

// ---- the user's uncommitted work -----------------------------------------------------------

bool literal_cd(const Words& w);

// One command line, checked against what was uncommitted when the request started. Where it cannot
// tell what a command would hit, it refuses: asking again by name costs a call, the other mistake
// costs the user's work.
class Keeper {
public:
    Keeper(const Where& where, const UserWork& work) : where_(where), work_(work) {}

    [[nodiscard]] std::optional<Redirect>
    check(std::string_view command, const std::filesystem::path& cwd, int depth) {
        const auto parsed = parse_commands(command);
        std::vector<std::filesystem::path> dirs{cwd}; // where the next command may run
        for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
            const auto& w = parsed.commands[at];
            const auto i = command_index(w);
            if (i >= w.size()) {
                continue;
            }
            const auto name = basename(w[i]);
            if (name == "cd" || name == "pushd") {
                change_dir(command, w, i, dirs);
                continue;
            }
            const Words args(w.begin() + static_cast<std::ptrdiff_t>(i) + 1, w.end());
            for (const auto& dir : dirs) {
                dir_ = dir;
                if (auto refused = nested(name, args, depth)) {
                    return refused;
                }
                // `rm $(…)`: the words come from another command.
                const bool spliced =
                    std::ranges::any_of(std::views::iota(i, w.size()), [&](std::size_t k) {
                        return parsed.expands[at][k] &&
                               w[k].find_first_of("$`") == std::string::npos;
                    });
                if (auto refused = one(command, name, w, args, spliced)) {
                    return refused;
                }
                // `git show HEAD:x > x` puts back what was committed: a revert by another name.
                // Any other `>` writes the file as the run means to, like the write tool.
                const auto g = git_call(w, dir_);
                if (g && (g->sub == "show" || g->sub == "cat-file")) {
                    if (auto refused =
                            written_over(command, "git " + g->sub + " >", parsed.redirects[at])) {
                        return refused;
                    }
                }
            }
        }
        return std::nullopt;
    }

private:
    using Found = std::optional<Redirect>;

    static void change_dir(std::string_view command,
                           const Words& w,
                           std::size_t i,
                           std::vector<std::filesystem::path>& dirs) {
        const Words cd{"cd", i + 1 < w.size() ? w[i + 1] : std::string{}};
        if (!literal_cd(cd)) {
            return; // unknown: what follows is still checked against where it was
        }
        const std::filesystem::path to(cd[1]);
        auto dir = (to.is_absolute() ? to : dirs.back() / to).lexically_normal();
        std::error_code ec;
        // A subshell's cd ends with it, and one that fails goes nowhere: then both count.
        if (!command.contains('(') && std::filesystem::is_directory(dir, ec)) {
            dirs.clear();
        }
        dirs.push_back(std::move(dir));
    }

    // `bash -c '…'`, `bash -lc '…'`, `eval …`.
    Found nested(std::string_view name, const Words& args, int depth) {
        if (depth == 3) {
            return std::nullopt;
        }
        const auto dir = dir_;
        if (name == "eval") {
            std::string joined;
            for (const auto& a : args) {
                joined += a + " ";
            }
            return check(joined, dir, depth + 1);
        }
        if (name != "bash" && name != "sh" && name != "zsh") {
            return std::nullopt;
        }
        for (std::size_t k = 0; k + 1 < args.size() && args[k].starts_with('-'); ++k) {
            if (!args[k].starts_with("--") && args[k].ends_with('c')) {
                return check(args[k + 1], dir, depth + 1);
            }
        }
        return std::nullopt;
    }

    Found one(std::string_view command,
              std::string_view name,
              const Words& w,
              const Words& args,
              bool spliced) {
        if (name == "rm" || name == "unlink" || name == "shred") {
            if (spliced) {
                return unseen(name);
            }
            return first_of(operands(args),
                            [&](const std::string& a) { return shell_target(command, name, a); });
        }
        if (name == "find") {
            return find(args);
        }
        if (name == "xargs") {
            return xargs(args);
        }
        const auto g = git_call(w, dir_);
        if (!g) {
            return std::nullopt;
        }
        const auto what = "git " + g->sub;
        static constexpr std::array<std::string_view, 4> kPaths{
            "restore", "checkout", "clean", "rm"};
        if (spliced && !has(g->args, "-b") && !has(g->args, "-B") &&
            std::ranges::find(kPaths, g->sub) != kPaths.end()) {
            return unseen(what);
        }
        if (g->sub == "restore") {
            return restore(*g);
        }
        if (g->sub == "checkout" || g->sub == "switch") {
            return checkout(*g, what);
        }
        if (g->sub == "reset" && (has(g->args, "--hard") || has(g->args, "--merge"))) {
            return whole_tree(*g, "git reset --hard", false);
        }
        if (g->sub == "clean") {
            return clean(*g);
        }
        if (g->sub == "rm" && !has(g->args, "--cached") && !flag(g->args, 'n', "--dry-run")) {
            return paths(*g, what, operands(g->args));
        }
        return std::nullopt;
    }

    template <class Check>
    static Found first_of(const Words& words, Check check) {
        for (const auto& word : words) {
            if (auto refused = check(word)) {
                return refused;
            }
        }
        return std::nullopt;
    }

    static bool has(const Words& args, std::string_view option) {
        return std::ranges::find(args, option) != args.end();
    }

    // `-f` also as one letter of `-fd`, up to a letter that takes the rest as its value (`-sHEAD`).
    static bool flag(const Words& args, char letter, std::string_view name) {
        return std::ranges::any_of(args, [&](const std::string_view a) {
            return a == name || (a.size() > 1 && a[0] == '-' && a[1] != '-' &&
                                 a.substr(0, a.find_first_of("sebBcC")).contains(letter));
        });
    }

    // The words that are no options; after `--` every one.
    static Words operands(const Words& args, std::span<const std::string_view> with_value = {}) {
        Words out;
        bool all = false;
        for (std::size_t k = 0; k < args.size(); ++k) {
            if (!all && args[k] == "--") {
                all = true;
            } else if (!all && std::ranges::find(with_value, args[k]) != with_value.end()) {
                ++k;
            } else if (all || !args[k].starts_with('-')) {
                out.push_back(args[k]);
            }
        }
        return out;
    }

    // ---- what would be lost ----

    Found shell_target(std::string_view command, std::string_view what, const std::string& word) {
        const auto from = word.find_first_of("$`");
        if (from != std::string::npos) {
            if (from == 0 && made_by_mktemp(command, word)) {
                return std::nullopt;
            }
            // A fixed place somewhere else (`/tmp/x-$i`) is none of the user's work.
            const std::filesystem::path fixed(word.substr(0, from));
            if (fixed.is_absolute() && !under(work_.root, fixed.parent_path()) &&
                !under(fixed, work_.root)) {
                return std::nullopt;
            }
            return unseen(what);
        }
        auto path = word;
        if (path == "~" || path.starts_with("~/")) {
            const char* home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe): never set here
            path = (home == nullptr ? "" : home) + path.substr(1);
        }
        const auto each = tools::search::expand_braces(path);
        if (!each) {
            return unseen(what);
        }
        return first_of(*each, [&](const std::string& p) { return target(what, p, Glob::shell); });
    }

    // `d=$(mktemp -d); …; rm -rf "$d"`
    static bool made_by_mktemp(std::string_view command, std::string_view word) {
        auto name = word.substr(1);
        if (name.starts_with('{')) {
            name.remove_prefix(1);
        }
        const auto end = std::ranges::find_if_not(name, [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
        });
        name = std::string_view(name.begin(), end);
        return !name.empty() && (command.contains(std::format("{}=$(mktemp", name)) ||
                                 command.contains(std::format("{}=\"$(mktemp", name)));
    }

    Found target(std::string_view what,
                 const std::filesystem::path& path,
                 Glob glob,
                 bool untracked_only = false,
                 bool spares_kept = false) {
        // git restore, checkout and rm touch no untracked file, and a clean without -x no ignored
        // one: kept/ is both (tmp/lol is in .git/info/exclude).
        if (const auto kept = where_.scratch / kKeptDir; !where_.scratch.empty() && !spares_kept) {
            // What was moved there is the user's, also in a tree that was clean.
            const UserWork moved{
                .root = std::filesystem::weakly_canonical(where_.scratch, ignored_),
                .files = {{.path = std::format("{}/", kKeptDir), .hash = {}, .untracked = true}},
                .incomplete = {}};
            if (!lost_with(moved, dir_, path, glob).empty()) {
                return Redirect{std::format(
                    "refused: {} holds files of the user's that were moved there instead of "
                    "deleted; nothing else has a copy. Delete the rest of the scratch dir by name.",
                    kept.string())};
            }
        }
        if (!work_.incomplete.empty() && lols_own(dir_ / path)) {
            return std::nullopt;
        }
        return refuse(what, lost_with(work_, dir_, path, glob, untracked_only, most()));
    }

    // Scratch and worktrees hold what agents made, not what the user had lying there.
    [[nodiscard]] bool lols_own(const std::filesystem::path& path) const {
        const auto p = path.lexically_normal();
        const auto inside = [&p](const std::filesystem::path& dir) {
            return !dir.empty() && under(p, dir.lexically_normal());
        };
        return inside(where_.scratch) || inside(work_.root / "tmp" / "lol") ||
               inside(work_.root / ".claude" / "worktrees");
    }

    Found paths(const GitCall& g, std::string_view what, const Words& specs) {
        if (std::ranges::any_of(g.args, [](const std::string& a) {
                return a.starts_with("--pathspec-from-file");
            })) {
            return unseen(what);
        }
        const auto dir = std::exchange(dir_, g.dir);
        auto refused = first_of(specs, [&](const std::string& spec) -> Found {
            if (spec == ":/" || spec == ":") {
                return whole_tree(g, what, false);
            }
            if (spec.starts_with(':') || spec.find_first_of("$`") != std::string::npos) {
                return unseen(what);
            }
            return target(what, spec, Glob::pathspec, false, true);
        });
        dir_ = dir;
        return refused;
    }

    // Commands over a whole checkout: another one (a worktree of the run's own) is not the user's.
    Found whole_tree(const GitCall& g, std::string_view what, bool untracked_only) {
        if (other_checkout(g)) {
            return std::nullopt;
        }
        return refuse(what,
                      lost_with(work_, work_.root, {}, Glob::pathspec, untracked_only, most()));
    }

    [[nodiscard]] bool other_checkout(const GitCall& g) const {
        std::error_code ec;
        auto top = std::filesystem::weakly_canonical(g.dir, ec);
        while (!ec && !top.empty() && !std::filesystem::exists(top / ".git", ec)) {
            if (top == top.parent_path()) {
                return false;
            }
            top = top.parent_path();
        }
        if (!ec && lols_own(top)) {
            return true; // a worktree of the run's own
        }
        return !ec && top != work_.root &&
               lost_with(work_, top, {}, Glob::pathspec)
                   .empty(); // a submodule with changes is theirs
    }

    // ---- git ----

    Found restore(const GitCall& g) {
        static constexpr std::array<std::string_view, 2> kWithValue{"-s", "--source"};
        if (flag(g.args, 'S', "--staged") && !flag(g.args, 'W', "--worktree")) {
            return std::nullopt; // the index only
        }
        return paths(g, "git restore", operands(g.args, kWithValue));
    }

    Found checkout(const GitCall& g, std::string_view what) {
        static constexpr std::array<std::string_view, 6> kWithValue{
            "-b", "-B", "-c", "-C", "--orphan", "--conflict"};
        if (flag(g.args, 'f', "--force") || has(g.args, "--discard-changes")) {
            return whole_tree(g, what, false);
        }
        if (g.sub == "switch") {
            return std::nullopt; // git itself keeps or refuses
        }
        return paths(g, what, operands(g.args, kWithValue));
    }

    Found clean(const GitCall& g) {
        static constexpr std::array<std::string_view, 2> kWithValue{"-e", "--exclude"};
        if (flag(g.args, 'n', "--dry-run")) {
            return std::nullopt;
        }
        auto specs = operands(g.args, kWithValue);
        const bool ignored = flag(g.args, 'x', "-x") || flag(g.args, 'X', "-X");
        if (specs.empty()) {
            specs.emplace_back(".");
        }
        for (const auto& spec : specs) {
            const auto path = (g.dir / spec).lexically_normal();
            if (ignored && !other_checkout(g) && under(work_.root, path)) {
                return Redirect{
                    "refused: `git clean -x` also deletes the ignored files git has no copy of, "
                    "like the user's .env. Delete the build directories by name instead."};
            }
            if (spec.starts_with(':')) {
                return whole_tree(g, "git clean", true);
            }
            if (other_checkout(g)) {
                continue;
            }
            if (auto refused = target("git clean", path, Glob::pathspec, true, !ignored)) {
                return refused;
            }
        }
        return std::nullopt;
    }

    // A redirection that truncates its file.
    Found written_over(std::string_view command,
                       std::string_view what,
                       const std::vector<Redir>& redirects) {
        for (const auto& r : redirects) {
            if ((r.op != ">" && r.op != ">|" && r.op != "&>") || r.target.empty()) {
                continue; // `>>` adds, `>&2` is a descriptor
            }
            if (auto refused = shell_target(command, what, r.target)) {
                return refused;
            }
        }
        return std::nullopt;
    }

    // ---- programs that delete what they find ----

    Found find(const Words& args) {
        const auto deletes = [&args] {
            if (has(args, "-delete")) {
                return true;
            }
            for (std::size_t k = 0; k + 1 < args.size(); ++k) {
                if ((args[k] == "-exec" || args[k] == "-execdir") && deleter(args, k + 1)) {
                    return true;
                }
            }
            return false;
        };
        if (!deletes()) {
            return std::nullopt;
        }
        Words from;
        for (const auto& a : args) {
            if (a.starts_with('-') || a == "(" || a == "!") {
                break;
            }
            from.push_back(a);
        }
        if (from.empty()) {
            from.emplace_back(".");
        }
        Words names;
        for (std::size_t k = 0; k + 1 < args.size(); ++k) {
            if (args[k] == "-name" || args[k] == "-iname" || args[k] == "-path" ||
                args[k] == "-ipath" || args[k] == "-wholename") {
                names.push_back(args[k + 1]);
            }
        }
        if (has(args, "!") || has(args, "-not") || has(args, "-o") || has(args, "-or")) {
            names.clear(); // what the names leave out, or more than they name
        }
        for (const auto& start : from) {
            if (start.find_first_of("$`") != std::string::npos) {
                return unseen("find");
            }
            if (!work_.incomplete.empty()) {
                if (auto refused = target("find", start, Glob::shell)) {
                    return refused;
                }
                continue;
            }
            UserWork found{.root = work_.root, .files = {}, .incomplete = {}};
            std::ranges::copy_if(
                work_.files, std::back_inserter(found.files), [&names](const UserFile& file) {
                    return std::ranges::all_of(
                        names, [&file](const std::string& n) { return named_by(file, n); });
                });
            if (auto refused =
                    refuse("find", lost_with(found, dir_, start, Glob::shell, false, most()))) {
                return refused;
            }
        }
        return std::nullopt;
    }

    // The program at args[k] deletes or reverts what it is handed.
    static bool deleter(const Words& args, std::size_t k) {
        while (k < args.size() && args[k].starts_with('-')) {
            ++k;
        }
        if (k >= args.size()) {
            return false;
        }
        const auto name = basename(args[k]);
        if (name == "git") {
            return has(args, "checkout") || has(args, "restore") || has(args, "clean") ||
                   has(args, "rm");
        }
        return name == "rm" || name == "unlink" || name == "shred";
    }

    Found xargs(const Words& args) {
        for (std::size_t k = 0; k < args.size(); ++k) {
            // The program is the first word that is no option, nor a count or a single character.
            if (args[k].starts_with('-') || args[k].size() < 2 ||
                std::isdigit(static_cast<unsigned char>(args[k].front())) != 0) {
                continue;
            }
            return deleter(args, k) ? unseen("xargs " + args[k]) : std::nullopt;
        }
        return std::nullopt;
    }

    // ---- answers ----

    // Losses the user's words allow are listed whole, to be copied; else three name the refusal.
    [[nodiscard]] std::size_t most() const {
        return work_.asked.empty() ? 3 : std::numeric_limits<std::size_t>::max();
    }

    Found unseen(std::string_view what) {
        const auto mine = lost_with(work_, work_.root, {}, Glob::pathspec, false, most());
        if (mine.empty()) {
            return std::nullopt; // nothing of the user's to lose
        }
        if (work_.incomplete.empty() && asked_for(mine)) {
            keep_.insert(keep_.end(), mine.begin(), mine.end());
            return std::nullopt; // all of it, as asked: a copy of each is kept first
        }
        if (work_.asked_all) {
            return refuse(what, mine); // no list to copy from: refused, with the way that keeps it
        }
        return Redirect{std::format(
            "refused: lol cannot see which files this {} would hit, and {} held the user's "
            "uncommitted work before this request. Name the files literally, only ones this run "
            "made.",
            what,
            mine.front())};
    }

    // The user's words let each file go: all of it asked for (or all untracked, and it is), or its
    // name in the words that ask; never one the same words say to keep.
    [[nodiscard]] bool asked_for(const std::vector<std::string>& files) const {
        return std::ranges::all_of(files, [this](const std::string& file) {
            const auto named = [&file](const std::string& words) { return names(words, file); };
            if (std::ranges::any_of(work_.spared, named)) {
                return false;
            }
            const auto* entry = work_.find(file);
            return work_.asked_all ||
                   (work_.asked_untracked && entry != nullptr && entry->untracked) ||
                   std::ranges::any_of(work_.asked, named);
        });
    }

    Found refuse(std::string_view what, std::vector<std::string> files) {
        if (files.empty()) {
            return std::nullopt;
        }
        if (work_.incomplete.empty() && !work_.asked.empty() && asked_for(files)) {
            keep_.insert(keep_.end(), files.begin(), files.end());
            return std::nullopt; // as asked: a copy of each is kept first
        }
        if (files.size() > 3) {
            files.resize(3);
        }
        const auto keep = shell_word((where_.scratch / kKeptDir).string());
        if (!work_.incomplete.empty()) {
            // No list, so no copy to keep first: what the words ask for goes onto a branch.
            const auto all =
                work_.asked_all
                    ? std::string(" The user asked for all of it to go, but lol cannot copy "
                                  "what it cannot list: keep it on a branch of its own, each "
                                  "a call of its own, `git switch -c <branch>`, `git add -A`, "
                                  "`git commit -m '<what>'`, `git switch -`, and name the "
                                  "branch in the report.")
                    : std::string();
            return Redirect{std::format(
                "refused: {} may lose the user's uncommitted work: lol could not record what was "
                "there before this request ({}). Leave files this run did not make as they are. "
                "To get one out of the way, move it: `mkdir -p {} && mv -n <file> {}/`.{}",
                what,
                work_.incomplete,
                keep,
                keep,
                all)};
        }
        std::string named;
        std::string moved; // as a call of its own, in the cwd, names them
        for (const auto& file : files) {
            named += (named.empty() ? "" : ", ") + file;
            const auto path = (work_.root / file).lexically_normal();
            const auto near = path.lexically_relative(where_.cwd);
            moved += " " + shell_word(near.empty() || *near.begin() == ".." ? path.string()
                                                                            : near.string());
        }
        const auto asked = work_.asked.empty()
                               ? std::string()
                               : std::string(" The user's words ask for a removal, but name "
                                             "neither these files nor their uncommitted changes "
                                             "as a whole.");
        return Redirect{std::format(
            "refused: {} would lose the user's uncommitted work, there since before this request: "
            "{}.{} It is not this run's to undo, whatever a check or a gap says: leave it, and say "
            "so in the report. To remove what this run made, name those files. Only when the "
            "user's own words ask for this, move it out of the way first, in a call of its own, "
            "and say "
            "in the report where it is now:\n"
            "mkdir -p {} && mv -n{} {}/",
            what,
            named,
            asked,
            keep,
            moved,
            keep)};
    }

public:
    [[nodiscard]] std::vector<std::string> kept() && {
        std::ranges::sort(keep_);
        const auto [first, last] = std::ranges::unique(keep_);
        keep_.erase(first, last);
        return std::move(keep_);
    }

private:
    const Where& where_;
    const UserWork& work_;
    std::filesystem::path dir_;
    std::error_code ignored_;
    std::vector<std::string> keep_; // losses as asked: copied to kept/ before the command runs
};

Verdict inspect_one(std::string_view command, const Where& start, int depth) {
    const auto parsed = parse_commands(command);
    const auto& commands = parsed.commands;
    // Where each command may run: `cd <literal dir>` moves there, but a subshell's cd ends with it
    // and one that fails goes nowhere, so then both places count (as Keeper::change_dir).
    std::vector<Where> wheres{start};
    for (std::size_t at = 0; at < commands.size(); ++at) {
        const auto& w = commands[at];
        const auto i = command_index(w);
        if (literal_cd(w)) {
            const std::filesystem::path to(w[1]);
            std::vector<Where> next;
            const auto add = [&next](Where place) {
                if (std::ranges::none_of(next,
                                         [&place](const Where& p) { return p.cwd == place.cwd; })) {
                    next.push_back(std::move(place));
                }
            };
            for (const auto& where : wheres) {
                auto moved = where;
                moved.cwd = (to.is_absolute() ? to : where.cwd / to).lexically_normal();
                std::error_code ec;
                if (command.contains('(') || !std::filesystem::is_directory(moved.cwd, ec)) {
                    add(where);
                }
                add(std::move(moved));
            }
            // A line of many relative cds in subshells doubles them each time: the newest count.
            constexpr std::size_t kMostPlaces = 32;
            if (next.size() > kMostPlaces) {
                next.erase(next.begin(), next.end() - static_cast<std::ptrdiff_t>(kMostPlaces));
            }
            wheres = std::move(next);
            continue;
        }
        for (const auto& where : wheres) {
            if (depth < 3 && i + 2 < w.size()) {
                const auto shell = basename(w[i]);
                if ((shell == "bash" || shell == "sh" || shell == "zsh") && w[i + 1] == "-c") {
                    if (auto v = inspect_one(w[i + 2], where, depth + 1); !allowed(v)) {
                        return v;
                    }
                }
            }
            if (auto r = check_gh(parsed, at, where)) {
                return *r;
            }
            const auto g = git_call(w, where.cwd);
            if (!g) {
                continue;
            }
            for (auto r : {check_worktree(*g, where), check_stash(*g), check_push(*g, where)}) {
                if (r) {
                    return *r;
                }
            }
        }
    }
    if (auto r = check_poll(parsed, start.background)) {
        return *r;
    }
    return Allow{};
}

// ---- unified diff walking ------------------------------------------------------------------
struct DiffLine {
    std::string_view file;
    std::uint64_t line = 0; // new-file line for '+' and ' ', 0 for '-'
    char kind = ' ';        // '+', '-'
    std::string_view text;
};

struct FileHeader {
    std::string path;
    bool deleted = false;
    bool added = false; // new in this diff, not a change of a file git already has
};

// A path as git prints it in a diff header: plain, or C-quoted when it holds a byte outside
// printable ASCII, a quote or a backslash ("caf\303\251/.env" with core.quotePath, the default).
std::string git_path(std::string_view p) {
    if (p.size() < 2 || p.front() != '"' || p.back() != '"') {
        return std::string(p);
    }
    p = p.substr(1, p.size() - 2);
    std::string out;
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (p[i] != '\\' || i + 1 == p.size()) {
            out.push_back(p[i]);
            continue;
        }
        const char e = p[++i];
        if (e >= '0' && e <= '7') {
            unsigned v = 0;
            std::size_t n = 0;
            for (; n < 3 && i < p.size() && p[i] >= '0' && p[i] <= '7'; ++n, ++i) {
                v = v * 8 + static_cast<unsigned>(p[i] - '0');
            }
            --i;
            out.push_back(static_cast<char>(v & 0xFFU));
            continue;
        }
        switch (e) {
        case 'n':
            out.push_back('\n');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'r':
            out.push_back('\r');
            break;
        case 'a':
            out.push_back('\a');
            break;
        case 'b':
            out.push_back('\b');
            break;
        case 'f':
            out.push_back('\f');
            break;
        case 'v':
            out.push_back('\v');
            break;
        default:
            out.push_back(e);
            break; // \" and \\ .
        }
    }
    return out;
}

// "-a,b" / "+c,d" → (start, count); a missing count is 1.
std::pair<std::uint64_t, std::uint64_t> hunk_range(std::string_view s) {
    std::uint64_t start = 0;
    std::uint64_t count = 1;
    auto r = std::from_chars(s.data(), s.data() + s.size(), start);
    if (r.ptr != s.data() + s.size() && *r.ptr == ',') {
        (void)std::from_chars(r.ptr + 1, s.data() + s.size(), count);
    }
    return {start, count};
}

// Reads a unified diff one line at a time: on_line for every added/removed line, on_file for every
// file the diff touches. Hunk line counts are tracked, so an added "++ x" or a removed "-- sql
// comment" inside a hunk is never mistaken for a file header. Holds one file header, nothing else,
// so a diff of any size streams through it.
template <typename OnLine, typename OnFile>
class DiffReader {
public:
    DiffReader(OnLine on_line, OnFile on_file)
        : on_line_(std::move(on_line)), on_file_(std::move(on_file)) {}

    void line(std::string_view line) {
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (old_left_ > 0 || new_left_ > 0) {
            const char k = line.empty() ? ' ' : line.front();
            const auto text = line.empty() ? line : line.substr(1);
            if (k == '+') {
                on_line_(
                    DiffLine{.file = file_.path, .line = next_new_++, .kind = '+', .text = text});
                new_left_ -= new_left_ > 0 ? 1 : 0;
            } else if (k == '-') {
                on_line_(DiffLine{.file = file_.path, .line = 0, .kind = '-', .text = text});
                old_left_ -= old_left_ > 0 ? 1 : 0;
            } else if (k == ' ') {
                ++next_new_;
                new_left_ -= new_left_ > 0 ? 1 : 0;
                old_left_ -= old_left_ > 0 ? 1 : 0;
            }
            return; // "\\ No newline at end of file" and friends
        }
        if (line.starts_with("diff --git ")) {
            flush();
            const bool quoted = line.ends_with('"');
            const auto b = line.rfind(quoted ? " \"b/" : " b/");
            file_.path = b == std::string_view::npos
                             ? std::string()
                             : git_path(quoted ? "\"" + std::string(line.substr(b + 4))
                                               : std::string(line.substr(b + 3)));
            have_file_ = true;
        } else if (line.starts_with("+++ ")) {
            auto field = line.substr(4);
            if (field.ends_with('\t')) {
                field.remove_suffix(1); // git ends an unquoted path holding a space with a tab
            }
            auto p = git_path(field);
            if (p == "/dev/null") {
                file_.deleted = true;
            } else {
                if (p.starts_with("b/")) {
                    p.erase(0, 2);
                }
                file_.path = std::move(p);
                have_file_ = true;
            }
        } else if (line.starts_with("deleted file mode")) {
            file_.deleted = true;
        } else if (line.starts_with("new file mode") || line == "--- /dev/null") {
            file_.added = true;
        } else if (line.starts_with("@@ -")) {
            const auto space = line.find(' ', 4);
            const auto plus = line.find(" +", 3);
            if (space == std::string_view::npos || plus == std::string_view::npos) {
                return;
            }
            const auto end_plus = line.find(' ', plus + 2);
            const auto old_range = hunk_range(line.substr(4, space - 4));
            const auto new_range = hunk_range(line.substr(plus + 2, end_plus - (plus + 2)));
            next_new_ = new_range.first;
            old_left_ = old_range.second;
            new_left_ = new_range.second;
        }
    }

    void finish() { flush(); }

    // The file the next line belongs to, and the new-file number of the next added line.
    [[nodiscard]] const std::string& file() const noexcept { return file_.path; }

    [[nodiscard]] std::uint64_t next_line() const noexcept { return next_new_; }

private:
    void flush() {
        if (have_file_) {
            on_file_(file_);
        }
        file_ = {};
        have_file_ = false;
    }

    OnLine on_line_;
    OnFile on_file_;
    FileHeader file_;
    bool have_file_ = false;
    std::uint64_t next_new_ = 0;
    std::uint64_t old_left_ = 0;
    std::uint64_t new_left_ = 0;
};

// The whole diff through a DiffReader.
template <typename OnLine, typename OnFile>
void walk_diff(std::string_view diff, OnLine on_line, OnFile on_file) {
    DiffReader reader(std::move(on_line), std::move(on_file));
    while (!diff.empty()) {
        const auto nl = diff.find('\n');
        reader.line(diff.substr(0, nl));
        diff = nl == std::string_view::npos ? std::string_view{} : diff.substr(nl + 1);
    }
    reader.finish();
}

std::size_t distinct_bytes(std::string_view body) {
    std::bitset<256> seen;
    for (const char c : body) {
        seen.set(static_cast<unsigned char>(c));
    }
    return seen.count();
}

bool random_looking(std::string_view body) {
    const bool digit = std::ranges::any_of(
        body, [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
    const bool alpha = std::ranges::any_of(
        body, [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; });
    return digit && alpha && distinct_bytes(body) >= 8;
}

bool word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The kind of the first key of config::kKeyShapes in `text`. A documented example (AWS's
// `…EXAMPLE` key) and a placeholder (`sk-xxxx…`) are no key.
std::optional<std::string_view> key_shape_in(std::string_view text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i > 0 && word_char(text[i - 1])) {
            continue; // a shape starts a word: "task-…" holds "sk-"
        }
        const config::KeyShape* shape = nullptr;
        for (const auto& s : config::kKeyShapes) {
            if (text.substr(i).starts_with(s.prefix) &&
                (shape == nullptr || s.prefix.size() > shape->prefix.size())) {
                shape = &s;
            }
        }
        if (shape == nullptr) {
            continue;
        }
        auto end = i + shape->prefix.size();
        while (end < text.size() && (word_char(text[end]) || text[end] == '-')) {
            ++end;
        }
        const auto tail = text.substr(i + shape->prefix.size(), end - i - shape->prefix.size());
        if (tail.size() >= shape->min_tail &&
            (shape->mixed ? random_looking(tail) : distinct_bytes(tail) >= 8) &&
            !tail.contains("EXAMPLE")) {
            return shape->kind;
        }
    }
    return std::nullopt;
}

constexpr std::string_view kPemKind = "PEM private key";

// Where a PEM private key header ends in `text`, npos when there is none.
std::size_t pem_header_end(std::string_view text) {
    static const boost::regex header(R"(-----BEGIN (?:[A-Z0-9]+ )*PRIVATE KEY-----)");
    boost::cmatch m;
    if (!boost::regex_search(text.data(), text.data() + text.size(), m, header)) {
        return std::string_view::npos;
    }
    return static_cast<std::size_t>(m[0].second - text.data());
}

// A PEM body: a run of 40 base64 characters. A header alone (a parser's constant, a doc) is no
// key.
bool pem_body(std::string_view text) {
    std::size_t run = 0;
    for (const char c : text) {
        run =
            std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '+' || c == '/' ? run + 1 : 0;
        if (run >= 40) {
            return true;
        }
    }
    return false;
}

bool env_file(std::string_view path) {
    const auto name = basename(path);
    if (name == ".env") {
        return true;
    }
    if (!name.starts_with(".env.")) {
        return false;
    }
    const auto suffix = name.substr(5);
    return suffix != "example" && suffix != "sample" && suffix != "template" && suffix != "dist" &&
           suffix != "test";
}

bool glob_match(std::string_view pattern, std::string_view name) {
    // '*' only; case-insensitive (Notes.md is as scratch as notes.md)
    std::size_t p = 0;
    std::size_t n = 0;
    std::size_t star = std::string_view::npos;
    std::size_t mark = 0;
    auto eq = [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) ==
               std::tolower(static_cast<unsigned char>(b));
    };
    while (n < name.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = n;
        } else if (p < pattern.size() && eq(pattern[p], name[n])) {
            ++p;
            ++n;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

// A marker that starts like an identifier must not continue one (`xit(` is not `exit(`).
bool contains_marker(std::string_view text, std::string_view needle) {
    const bool ident = std::isalpha(static_cast<unsigned char>(needle.front())) != 0;
    for (auto pos = text.find(needle); pos != std::string_view::npos;
         pos = text.find(needle, pos + 1)) {
        if (!ident || pos == 0 || std::isalnum(static_cast<unsigned char>(text[pos - 1])) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string head_stamp(std::filesystem::path dir) {
    std::error_code ec;
    while (!std::filesystem::exists(dir / ".git", ec)) {
        if (!dir.has_relative_path()) {
            return {};
        }
        dir = dir.parent_path();
    }
    const auto git = git_dir(dir);
    const auto size = std::filesystem::file_size(git / "logs" / "HEAD", ec);
    std::string stamp = ec ? std::string{} : std::to_string(size);
    // Without a reflog (core.logAllRefUpdates off): HEAD and the commit of the branch it names.
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream in(path);
        std::string line;
        std::getline(in, line);
        return line;
    };
    const auto head = read(git / "HEAD");
    constexpr std::string_view kRef = "ref: ";
    stamp += ' ' + head;
    if (head.starts_with(kRef)) {
        // A linked worktree keeps its branches in the main checkout's git dir.
        const auto common = read(git / "commondir");
        stamp += ' ' + read((common.empty() ? git : git / common) / head.substr(kRef.size()));
    }
    return stamp;
}

std::vector<std::vector<std::string>> command_words(std::string_view command) {
    auto commands = simple_commands(command);
    for (auto& w : commands) {
        w.erase(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(command_index(w)));
    }
    std::erase_if(commands, [](const Words& w) { return w.empty(); });
    return commands;
}

Verdict inspect_command(std::string_view command, const Where& where) {
    if (auto v = inspect_one(command, where, 0); !allowed(v) || where.user_work == nullptr) {
        return v;
    }
    Keeper keeper(where, *where.user_work);
    if (auto refused = keeper.check(command, where.cwd, 0)) {
        return *refused;
    }
    return Allow{.keep = std::move(keeper).kept()};
}

std::expected<std::string, std::string> keep_copies(const Allow& allow, const Where& where) {
    if (allow.keep.empty() || where.user_work == nullptr) {
        return std::string();
    }
    if (where.scratch.empty()) {
        return std::unexpected(std::string(
            "not run: the user's files this command loses must be copied to the scratch dir "
            "first, and there is none here. Move them out of the way by name instead."));
    }
    namespace fs = std::filesystem;
    const auto kept = where.scratch / kKeptDir;
    // Is anything at `p`? An entry that cannot be looked up (a directory not searchable) is an
    // error, never a free name: asked again and again, it would loop for ever.
    const auto there = [](const fs::path& p, std::error_code& ec) {
        const auto type = fs::symlink_status(p, ec).type();
        if (type == fs::file_type::not_found) {
            ec.clear();
            return false;
        }
        return !ec;
    };
    std::string copied;
    for (const auto& file : allow.keep) {
        const auto from = where.user_work->root / fs::path(file).relative_path();
        std::error_code ec;
        if (!there(from, ec) && !ec) {
            continue; // gone already: nothing to keep
        }
        auto to = (kept / fs::path(file).relative_path()).lexically_normal();
        if (to.filename().empty()) {
            to = to.parent_path(); // `data/`, a directory of the user's
        }
        // An earlier copy stays: the newer one takes the first free `.N`.
        const auto base = to;
        for (int n = 1; !ec && there(to, ec); ++n) {
            to = base;
            to += std::format(".{}", n);
        }
        if (!ec) {
            fs::create_directories(to.parent_path(), ec);
        }
        if (!ec) {
            fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
        }
        if (ec) {
            return std::unexpected(std::format(
                "not run: the user's {} could not be copied to {} first ({}). Move it out of the "
                "way by name instead.",
                file,
                kept.string(),
                ec.message()));
        }
        copied += (copied.empty() ? "" : ", ") + file;
    }
    if (copied.empty()) {
        return std::string();
    }
    return std::format("kept a copy of the user's {} in {}/ first, as their words asked for this "
                       "loss; say so in the report",
                       copied,
                       kept.string());
}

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

std::string shell_line(const Parsed& parsed, std::span<const std::size_t> ks) {
    std::string out;
    for (const auto k : ks) {
        out += out.empty() ? "" : " && ";
        out += shell_line(parsed, k);
    }
    return out;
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

// `cd <dir>` with a directory known before it runs (no `-`, `~`, `$`, globs).
bool literal_cd(const Words& w) {
    if (w.size() != 2 || w[0] != "cd") {
        return false;
    }
    const std::string_view d = w[1];
    return !d.empty() && !d.starts_with('-') && !d.starts_with('~') &&
           d.find_first_of("$*?[`") == std::string_view::npos;
}

// Loops, conditionals, pipes and subshells make a re-quoted split unreliable; redirections are
// given back as they were.
bool plain_sequence(std::string_view command,
                    const Parsed& parsed,
                    std::span<const std::size_t> steps) {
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
    if (command.find_first_of("`(") != std::string_view::npos) {
        return false;
    }
    return std::ranges::none_of(steps, [&parsed](std::size_t k) {
        const auto& w = parsed.commands[k];
        return parsed.pipes_on[k] || (k > 0 && parsed.pipes_on[k - 1]) ||
               (!w.empty() && std::ranges::find(kKeywords, w[0]) != kKeywords.end());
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

// The message command `at` would record: its -m texts and what -F names (a file, or `-` fed by a
// here-document). Paths and other arguments are not public text.
CommitMessage commit_message(const GitCall& g, const Parsed& parsed, std::size_t at) {
    CommitMessage out;
    const auto& flags = parsed.expands[at];
    const auto first = flags.size() - g.args.size(); // the args are the command's last words
    const auto add_file = [&](std::string_view name, bool expands) {
        if (name == "-") {
            if (parsed.heredocs.empty()) {
                out.unread = "`-` is standard input, which lol can read only as a here-document";
                return;
            }
            out.text += parsed.heredocs;
            out.expands = out.expands || parsed.heredoc_expands;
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
        if (a.starts_with("--message=") || a.starts_with("--file=")) {
            option = a[2] == 'm' ? 'm' : 'F';
            value = a.substr(a.find('=') + 1);
        } else if (a == "--message" || a == "--file") {
            option = a[2] == 'm' ? 'm' : 'F';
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
        "not run: `git commit` must run alone in its bash call (after `cd <dir> &&` at most), so "
        "lol can check exactly what it commits for secrets.";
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
    // Its own pipeline (`git commit … | tail`): what pipes into or out of it is no step of its
    // own, and is dropped: lol caps a long output anyway.
    auto first = at;
    while (first > 0 && parsed.pipes_on[first - 1]) {
        --first;
    }
    auto last = at;
    while (last + 1 < commands.size() && parsed.pipes_on[last]) {
        ++last;
    }
    // Allowed beside it: `cd <literal dir>` before it, and nothing else.
    auto dir = cwd;
    std::vector<std::size_t> before;
    std::vector<std::size_t> after;
    for (std::size_t k = 0; k < commands.size(); ++k) {
        if (k < first) {
            before.push_back(k);
        } else if (k > last) {
            after.push_back(k);
        }
    }
    if (before.size() == 1 && after.empty() && literal_cd(commands[before.front()])) {
        const std::filesystem::path d(commands[before.front()][1]);
        dir = (d.is_absolute() ? d : dir / d).lexically_normal();
        before.clear();
    }
    const auto i = command_index(commit);
    const bool redirected = std::ranges::any_of(commit.begin(),
                                                commit.begin() + static_cast<std::ptrdiff_t>(i),
                                                [](const std::string& a) {
                                                    return a.starts_with("GIT_DIR=") ||
                                                           a.starts_with("GIT_WORK_TREE=") ||
                                                           a.starts_with("GIT_INDEX_FILE=");
                                                }) ||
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
    plan.scope = scope_of(*g);
    plan.dir = g->dir;
    // The message is public text: a substitution in it pastes command output (local paths, env
    // values) into the history, and lol only sees the literal words before the shell runs.
    const auto message = commit_message(*g, parsed, at);
    if (message.expands) {
        plan.refusal = std::string(
            "not run: this commit has a shell substitution (`$(…)`, backticks, `${…}` or `$NAME`), "
            "which pastes local output into a public commit message. Write the message literally "
            "in "
            "single quotes (`git commit -m '…'`), or write it to a file with the write tool and "
            "run `git commit -F <file>`.");
        return plan;
    }
    if (!message.unread.empty()) {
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
    const bool piped = first != at || last != at;
    if (before.empty() && after.empty() && !piped) {
        return plan;
    }
    const auto commit_line = shell_line(parsed, at);
    const auto no_pipe =
        piped ? std::string_view(" Without the pipe: lol caps a long output.") : std::string_view();
    std::vector<std::size_t> steps = before;
    steps.insert(steps.end(), after.begin(), after.end());
    if (steps.empty()) {
        plan.refusal = std::format("{}{} Run this:\n  {}", kWhy, no_pipe, commit_line);
        return plan;
    }
    if (!plain_sequence(command, parsed, steps)) {
        plan.refusal = std::format(
            "{}{} Run the other commands in separate bash calls (the cwd carries over between "
            "calls), and this alone:\n  {}",
            kWhy,
            no_pipe,
            commit_line);
        return plan;
    }
    std::string list;
    int n = 0;
    auto step = [&](const std::string& line) { list += std::format("\n  {}. {}", ++n, line); };
    if (!before.empty()) {
        step(shell_line(parsed, before));
    }
    step(commit_line);
    if (!after.empty()) {
        step(shell_line(parsed, after));
    }
    plan.refusal = std::format("{}{} Run these as separate bash calls, in order (the cwd carries "
                               "over):{}",
                               kWhy,
                               no_pipe,
                               list);
    return plan;
}

// The secret checks of one diff, fed a line at a time: the hits found so far, no diff text kept.
class SecretScanner::Impl {
public:
    explicit Impl(const config::Scrubber* known)
        : reader_([this](const DiffLine& added) { on_line(added); },
                  [this](const FileHeader& f) {
                      // A .env git already has is judged by what is added to it, like any file.
                      if (!f.deleted && f.added && env_file(f.path)) {
                          add(f.path, 0, ".env file");
                      }
                  })
        , known_(known) {}

    void line(std::string_view l) { reader_.line(l); }

    // A line too long to hold: an added one is a hit (it cannot be checked), then it counts as the
    // line it was, by its first character alone, so the hunk numbering stays right.
    void too_long(char marker) {
        if (marker == '+') {
            add(reader_.file(),
                reader_.next_line(),
                "a line over 1 MiB, too long to check for secrets (commit it apart, or split it)");
        }
        reader_.line(std::string_view(&marker, 1));
    }

    std::vector<SecretHit> finish() {
        reader_.finish();
        return std::move(hits_);
    }

private:
    // Hits come in diff order, so a repeat of (file, line, kind) can only sit among the last hits
    // of that same line: only those are compared, never the whole list.
    void add(std::string_view file, std::uint64_t line, std::string_view kind) {
        bool dup = false;
        for (auto h = hits_.rbegin(); h != hits_.rend() && h->file == file && h->line == line;
             ++h) {
            dup = dup || h->kind == kind;
        }
        if (!dup) {
            hits_.push_back(
                SecretHit{.file = std::string(file), .line = line, .kind = std::string(kind)});
        }
    }

    void on_line(const DiffLine& added) {
        if (added.kind != '+') {
            return;
        }
        // A PEM header on the line before: a key when this line is its body.
        if (pem_ && pem_->first == added.file && pem_body(added.text)) {
            add(added.file, pem_->second, kPemKind);
        }
        pem_.reset();
        if (const auto kind = key_shape_in(added.text)) {
            add(added.file, added.line, *kind);
        }
        if (known_ != nullptr && known_->holds_literal(added.text)) {
            add(added.file, added.line, "configured API key");
        }
        if (const auto end = pem_header_end(added.text); end != std::string_view::npos) {
            if (pem_body(added.text.substr(end))) {
                add(added.file, added.line, kPemKind); // "…-----\nMIIE…" in one string
            } else {
                pem_.emplace(std::string(added.file), added.line);
            }
        }
    }

    using OnLine = std::function<void(const DiffLine&)>;
    using OnFile = std::function<void(const FileHeader&)>;
    DiffReader<OnLine, OnFile> reader_;
    std::vector<SecretHit> hits_;
    const config::Scrubber* known_;
    std::optional<std::pair<std::string, std::uint64_t>> pem_; // file, line of a bare header
};

SecretScanner::SecretScanner(const config::Scrubber* known) : impl_(std::make_unique<Impl>(known)) {
}

SecretScanner::~SecretScanner() = default;

void SecretScanner::feed(std::string_view chunk) {
    while (!chunk.empty()) {
        const auto nl = chunk.find('\n');
        const auto piece = chunk.substr(0, nl);
        if (overlong_) { // the rest of a line already reported: skipped to its end
            if (nl == std::string_view::npos) {
                return;
            }
            overlong_ = false;
            impl_->too_long(marker_);
        } else if (partial_.size() + piece.size() > kMaxLine) {
            marker_ = partial_.empty() ? piece.front() : partial_.front();
            partial_.clear();
            partial_.shrink_to_fit(); // the memory goes back now, not at the next line
            if (nl == std::string_view::npos) {
                overlong_ = true;
                return;
            }
            impl_->too_long(marker_);
        } else if (nl == std::string_view::npos) {
            partial_ += chunk;
            return;
        } else if (partial_.empty()) {
            impl_->line(piece);
        } else {
            partial_ += piece;
            impl_->line(partial_);
            partial_.clear();
        }
        chunk.remove_prefix(nl + 1);
    }
}

std::vector<SecretHit> SecretScanner::finish() && {
    if (overlong_) {
        impl_->too_long(marker_);
        overlong_ = false;
    } else if (!partial_.empty()) {
        impl_->line(partial_);
        partial_.clear();
    }
    return impl_->finish();
}

std::vector<SecretHit> scan_diff(std::string_view unified_diff, const config::Scrubber* known) {
    SecretScanner scanner(known);
    scanner.feed(unified_diff);
    return std::move(scanner).finish();
}

Verdict secrets_verdict(const std::vector<SecretHit>& hits) {
    if (hits.empty()) {
        return Allow{};
    }
    std::string msg = "refused: this commit would add secrets to git:\n";
    for (const auto& h : hits) {
        msg += h.line == 0 ? std::format("- {}: {}\n", h.file, h.kind)
                           : std::format("- {}:{}: {}\n", h.file, h.line, h.kind);
    }
    msg += "fix: move the value to an env var or secret store, `git restore --staged <file>`, add "
           "files that must never be committed (like .env) to .gitignore, then commit again.";
    return Redirect{std::move(msg)};
}

Verdict check_commit_diff(std::string_view unified_diff) {
    return secrets_verdict(scan_diff(unified_diff));
}

namespace {

// `/home/<name>` with nothing under it: a home of this machine's, or a web route (a feed or a
// settings page under `/home` or `/Users`) that only starts like one.
bool local_home(std::string_view name) {
    const auto user = [](const char* var) {
        const char* v = std::getenv(var); // NOLINT(concurrency-mt-unsafe): never set after start
        return v == nullptr ? std::string_view() : std::string_view(v);
    };
    std::error_code ec;
    return name == user("USER") || name == basename(user("HOME")) ||
           std::filesystem::is_directory(std::filesystem::path("/home") / name, ec) ||
           std::filesystem::is_directory(std::filesystem::path("/Users") / name, ec);
}

} // namespace

std::optional<std::string> scan_public_text(std::string_view text, const config::Scrubber* known) {
    // A home dir with a real user name; CI and doc placeholders (/home/runner, /home/user) pass.
    static const boost::regex home_re(
        R"((?:^|[^A-Za-z0-9_.-])(/(?:home|Users)/([A-Za-z0-9_.-]+)))");
    static const boost::regex scratch_re(R"(/tmp/claude-[0-9]+/)");
    static constexpr std::array<std::string_view, 5> kPlaceholder{
        "runner", "user", "app", "you", "me"};
    const auto secret = [](std::size_t n, std::string_view kind) {
        return std::format(
            "refused: line {} holds a secret ({}); remove it and send again", n, kind);
    };
    std::size_t n = 0;
    std::size_t pem_line = 0; // a bare PEM header there: a key when this line is its body
    for (const auto line : std::views::split(text, '\n')) {
        ++n;
        const std::string_view l(line.begin(), line.end());
        if (pem_line != 0 && pem_body(l)) {
            return secret(pem_line, kPemKind);
        }
        pem_line = 0;
        if (const auto kind = key_shape_in(l)) {
            return secret(n, *kind);
        }
        if (known != nullptr && known->holds_literal(l)) {
            return secret(n, "configured API key");
        }
        if (const auto end = pem_header_end(l); end != std::string_view::npos) {
            if (pem_body(l.substr(end))) {
                return secret(n, kPemKind);
            }
            pem_line = n;
        }
        const char* b = l.data();
        const char* e = b + l.size();
        boost::cmatch m;
        for (const char* from = b; boost::regex_search(from, e, m, home_re); from = m[0].second) {
            const std::string_view name(m[2].first, m[2].second);
            const bool deeper = m[0].second + 1 < e && *m[0].second == '/' &&
                                std::isspace(static_cast<unsigned char>(m[0].second[1])) == 0;
            if (std::ranges::find(kPlaceholder, name) == kPlaceholder.end() &&
                (deeper || local_home(name))) {
                return std::format("refused: line {} names a local home directory. Use a "
                                   "repo-relative path, or drop the local output, and send again",
                                   n);
            }
        }
        if (boost::regex_search(b, e, m, scratch_re)) {
            return std::format("refused: line {} names a local scratch path. Drop it and send "
                               "again",
                               n);
        }
    }
    return std::nullopt;
}

std::optional<WriteRedirect> redirect_write(const std::filesystem::path& target,
                                            const Where& where) {
    if (where.repo_root.empty()) {
        return std::nullopt;
    }
    const auto t = target.lexically_normal();
    if (t.parent_path() != where.repo_root.lexically_normal()) {
        return std::nullopt;
    }
    std::error_code ec;
    if (std::filesystem::exists(t, ec)) {
        return std::nullopt; // an existing root file is the repo's own, not scratch
    }
    static constexpr std::array<std::string_view, 8> kScratch{
        "*.log", "notes*.md", "test_*.py", "out.*", "output.*", "scratch*", "tmp*.*", "debug*.*"};
    const auto name = t.filename().string();
    if (std::ranges::none_of(kScratch, [&](std::string_view p) { return glob_match(p, name); })) {
        return std::nullopt;
    }
    // `debug.go` beside `main.go`: a source file of a project that keeps its code at the root.
    static constexpr std::array<std::string_view, 24> kSource{
        ".go",  ".py", ".rs",    ".c",   ".cc",  ".cpp",  ".h",   ".hpp",
        ".js",  ".ts", ".tsx",   ".jsx", ".rb",  ".java", ".kt",  ".swift",
        ".php", ".cs", ".scala", ".ex",  ".exs", ".lua",  ".zig", ".sh"};
    const auto ext = t.extension().string();
    if (std::ranges::find(kSource, ext) != kSource.end()) {
        for (const auto& entry : std::filesystem::directory_iterator(where.repo_root, ec)) {
            if (entry.path().extension() == ext && entry.is_regular_file(ec)) {
                return std::nullopt;
            }
        }
    }
    auto to = where.repo_root / "tmp" / "lol" / name;
    return WriteRedirect{
        .path = to,
        .note = std::format("{} looks like scratch, so it went to {} instead of the repo root "
                            "(keep the root lean; scratch lives in tmp/lol/)",
                            name,
                            to.string())};
}

std::vector<Loosening> loosened(std::string_view unified_diff) {
    struct Marker {
        std::string_view needle;
        std::string_view what;
    };

    static constexpr std::array<Marker, 24> kMarkers{{
        {.needle = "eslint-disable", .what = "lint rule disabled (eslint-disable)"},
        {.needle = "# noqa", .what = "lint rule disabled (# noqa)"},
        {.needle = "NOLINT", .what = "lint rule disabled (NOLINT)"},
        {.needle = "//nolint", .what = "lint rule disabled (//nolint)"},
        {.needle = "rubocop:disable", .what = "lint rule disabled (rubocop:disable)"},
        {.needle = "@ts-ignore", .what = "type check disabled (@ts-ignore)"},
        {.needle = "@ts-nocheck", .what = "type check disabled (@ts-nocheck)"},
        {.needle = "#[allow(", .what = "lint rule disabled (#[allow(…)])"},
        {.needle = "pylint: disable", .what = "lint rule disabled (pylint: disable)"},
        {.needle = "pylint:disable", .what = "lint rule disabled (pylint:disable)"},
        {.needle = "biome-ignore", .what = "lint rule disabled (biome-ignore)"},
        {.needle = "@pytest.mark.skip", .what = "test skipped (pytest skip)"},
        {.needle = ".skip(", .what = "test skipped (.skip)"},
        {.needle = "it.only(", .what = "tests narrowed (.only)"},
        {.needle = "describe.only(", .what = "tests narrowed (.only)"},
        {.needle = "test.only(", .what = "tests narrowed (.only)"},
        {.needle = "xit(", .what = "test skipped (xit)"},
        {.needle = "xdescribe(", .what = "tests skipped (xdescribe)"},
        {.needle = "xfail", .what = "test marked xfail"},
        {.needle = "t.Skip(", .what = "test skipped (t.Skip)"},
        {.needle = "#[ignore]", .what = "test ignored (#[ignore])"},
        {.needle = "SKIP(", .what = "test skipped (SKIP)"},
        {.needle = "@Disabled", .what = "test disabled (@Disabled)"},
        {.needle = "pytest.skip(", .what = "test skipped (pytest.skip)"},
    }};
    static const boost::regex coverage_re(
        R"(\b(fail_under|fail-under|cov-fail-under|coverageThreshold|branches|lines|functions|statements|min_coverage|minimum_coverage)\b[^0-9\n]{0,12}([0-9]+(?:\.[0-9]+)?))");
    const auto trimmed = [](std::string_view line) {
        const auto from = line.find_first_not_of(" \t\r");
        return from == std::string_view::npos
                   ? std::string_view{}
                   : line.substr(from, line.find_last_not_of(" \t\r") - from + 1);
    };
    std::vector<Loosening> out;
    std::map<std::string, double> removed; // key → old floor, per file
    std::string file;
    auto coverage = [](std::string_view text) -> std::optional<std::pair<std::string, double>> {
        boost::cmatch m;
        if (!boost::regex_search(text.data(), text.data() + text.size(), m, coverage_re)) {
            return std::nullopt;
        }
        double v = 0;
        const auto s = std::string_view(m[2].first, static_cast<std::size_t>(m[2].length()));
        (void)std::from_chars(s.data(), s.data() + s.size(), v);
        return std::pair{std::string(m[1].first, m[1].second), v};
    };
    walk_diff(
        unified_diff,
        [&](const DiffLine& dl) {
            if (dl.file != file) {
                file = std::string(dl.file);
                removed.clear();
            }
            if (dl.kind == '-') {
                if (auto c = coverage(dl.text)) {
                    removed[c->first] = c->second;
                }
                return;
            }
            for (const auto& mk : kMarkers) {
                if (contains_marker(dl.text, mk.needle)) {
                    out.push_back(Loosening{.file = file,
                                            .line = dl.line,
                                            .what = std::string(mk.what),
                                            .text = std::string(trimmed(dl.text))});
                    break;
                }
            }
            if (auto c = coverage(dl.text)) {
                if (const auto it = removed.find(c->first);
                    it != removed.end() && c->second < it->second) {
                    out.push_back(Loosening{
                        .file = file,
                        .line = dl.line,
                        .what = std::format(
                            "coverage floor lowered ({} {} → {})", c->first, it->second, c->second),
                        .text = std::string(trimmed(dl.text))});
                }
            }
        },
        [](const FileHeader&) {});
    return out;
}

} // namespace lol::guards
