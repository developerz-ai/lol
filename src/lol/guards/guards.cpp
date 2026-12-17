#include "lol/guards/guards.hpp"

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
#include <iterator>
#include <map>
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

struct Parsed {
    std::vector<Words> commands;
    std::vector<std::vector<bool>>
        expands;                  // per word: the shell expands something in (or after) it
    std::vector<bool> writes;     // per command: its output goes to a file
    bool subshell = false;        // `( … )`: a cd in it ends with it
    std::string heredocs;         // every here-document body, one after the other
    bool heredoc_expands = false; // one of them has an expansion and a bare delimiter
};

// Whether the unquoted `>` at `i` sends output to a file: not `2>&1`, not `> /dev/null`.
bool writes_file(std::string_view text, std::size_t i) {
    i = std::min(text.find_first_not_of(">| \t", i), text.size());
    const auto target = text.substr(i);
    if (target.starts_with('&')) {
        return false;
    }
    constexpr std::string_view kNull = "/dev/null";
    return !target.starts_with(kNull) ||
           (target.size() > kNull.size() &&
            !std::string_view(" \t\n;&|)").contains(target[kNull.size()]));
}

// Splits a command line into simple commands (at ; & | && || newlines, $( ) and backticks), each
// a list of words with quotes removed. Here-document bodies are data, never commands. Not a shell
// parser: enough to see what a command runs.
Parsed parse_commands(std::string_view text) {
    Parsed out;
    Words words;
    std::string word;
    bool in_word = false;
    std::vector<bool> flags; // one per word
    bool expanding = false;  // the current word
    bool writing = false;    // the current command
    auto end_word = [&] {
        if (in_word) {
            words.push_back(std::exchange(word, {}));
            flags.push_back(std::exchange(expanding, false));
            in_word = false;
        }
    };
    auto end_command = [&] {
        end_word();
        if (!words.empty()) {
            out.commands.push_back(std::exchange(words, {}));
            out.expands.push_back(std::exchange(flags, {}));
            out.writes.push_back(writing);
        }
        writing = false;
    };
    // A bare `$(…)` ends the command here: its output lands in the word before it.
    auto splice = [&] {
        end_word();
        if (!flags.empty()) {
            flags.back() = true;
        }
        end_command();
    };
    char quote = 0;
    std::vector<Heredoc> pending; // opened on this line, their bodies start after the newline
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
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
            break;
        case '\\':
            if (i + 1 < text.size()) {
                const char next = text[++i];
                if (next != '\n') {
                    word.push_back(next);
                    in_word = true;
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
            if (text.substr(i, 3) == "<<<") {
                end_word(); // a here-string: one operator, its word is data on this line
                i += 2;
            } else if (auto h = heredoc_at(text, i)) {
                end_word();
                pending.push_back(std::move(*h));
            } else {
                word.push_back(c);
                in_word = true;
            }
            break;
        case '\n':
            end_command();
            for (const auto& h : pending) {
                const auto from = i + 1;
                i = skip_heredoc_body(text, from, h) - 1;
                const auto body = text.substr(std::min(from, text.size()), i + 1 - from);
                out.heredocs += body;
                for (std::size_t k = 0; !h.literal && k < body.size(); ++k) {
                    if (body[k] == '\\') {
                        ++k;
                    } else if (expansion_at(body, k)) {
                        out.heredoc_expands = true;
                    }
                }
            }
            pending.clear();
            break;
        case '`':
            splice();
            break;
        case '(':
            out.subshell = true;
            end_command();
            break;
        case ';':
        case '&':
        case '|':
        case ')':
            end_command();
            break;
        case '>':
            writing = writing || writes_file(text, i);
            [[fallthrough]];
        default:
            word.push_back(c);
            in_word = true;
            break;
        }
    }
    end_command();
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
    if (g.sub != "stash") {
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

std::optional<Redirect> check_push(const GitCall& g, const Where& where) {
    if (g.sub != "push") {
        return std::nullopt;
    }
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
    const auto current = read_head_branch(where.repo_root);
    auto target_of = [&current](std::string_view spec) {
        const auto colon = spec.find(':');
        std::string_view t = colon == std::string_view::npos ? spec : spec.substr(colon + 1);
        if (t.starts_with("refs/heads/")) {
            t.remove_prefix(11);
        }
        return t == "HEAD" ? current : std::string(t);
    };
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

std::optional<Redirect> check_poll(const std::vector<Words>& commands) {
    static constexpr std::string_view kAdvice =
        "refused: a poll loop burns turns and tokens. Run the long command with background:true; "
        "lol wakes you with a reminder when it exits (no sleep loops, no watch).";
    // One entry per open loop: did a sleep run inside it (or as its condition)?
    std::vector<bool> loops;
    for (const auto& w : commands) {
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
        if (word == "while" || word == "until" || word == "for") {
            // `while sleep 5; do …`: the condition itself is the sleep
            loops.push_back(word != "for" && i + 1 < w.size() && basename(w[i + 1]) == "sleep");
        } else if (!loops.empty() && basename(word) == "sleep") {
            loops.back() = true;
        } else if (!loops.empty() && word == "done") {
            if (loops.back()) {
                return Redirect{std::string(kAdvice)};
            }
            loops.pop_back();
        }
    }
    return std::nullopt;
}

// GitHub text written through a shell: `gh pr create --body "…$(…)…"` expands substitutions and
// variables inside double quotes, so command output (local paths, env values) lands in a public
// PR. pr_write takes the text as a tool argument, which no shell ever sees, and scans it first.
std::optional<Redirect> check_gh(const Parsed& parsed, std::size_t at) {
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
    if (noun == "pr" && verb == "create") {
        return Redirect{std::string(
            "not run: `gh pr create` puts shell-expanded text into a public PR. Use pr_write "
            "{action: \"create\", title, body}: the text is a tool argument no shell touches, "
            "and lol checks it for secrets and local paths before posting.")};
    }
    const bool inline_body = has("--body") || has("-b");
    // `-` is a file only as a here-document the shell leaves alone: any other standard input
    // (`<<<`, `<`, a pipe) is text lol never sees.
    const bool from_stdin = std::ranges::any_of(rest, [](const std::string& a) {
        return a == "-" || a == "-F-" || a == "-F=-" || a == "--body-file=-";
    });
    const bool from_file = (has("--body-file") || has("-F")) &&
                           (!from_stdin || (!parsed.heredocs.empty() && !parsed.heredoc_expands));
    const bool unseen_body = from_stdin && !from_file;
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
            "the text, and lol checks it before posting. For text outside a thread, write it with "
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
        if (g->sub == "show" || g->sub == "cat-file") {
            return written_over(*g);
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
                 bool untracked_only = false) {
        if (const auto kept = where_.scratch / kKeptDir; !where_.scratch.empty()) {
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
        return refuse(what, lost_with(work_, dir_, path, glob, untracked_only));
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
            return target(what, spec, Glob::pathspec);
        });
        dir_ = dir;
        return refused;
    }

    // Commands over a whole checkout: another one (a worktree of the run's own) is not the user's.
    Found whole_tree(const GitCall& g, std::string_view what, bool untracked_only) {
        if (other_checkout(g)) {
            return std::nullopt;
        }
        return refuse(what, lost_with(work_, work_.root, {}, Glob::pathspec, untracked_only));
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
            if (auto refused = target("git clean", path, Glob::pathspec, true)) {
                return refused;
            }
        }
        return std::nullopt;
    }

    // `git show HEAD:x > x`
    Found written_over(const GitCall& g) {
        for (std::size_t k = 0; k < g.args.size(); ++k) {
            const auto at = g.args[k].rfind('>');
            if (at == std::string::npos || (at > 0 && g.args[k][at - 1] == '>')) {
                continue; // `>>` adds
            }
            const auto rest = g.args[k].substr(at + 1);
            const auto to = rest.empty() && k + 1 < g.args.size() ? g.args[k + 1] : rest;
            if (to.empty() || to.starts_with('&')) {
                continue;
            }
            if (auto refused = target("git " + g.sub + " >", to, Glob::shell)) {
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
            if (auto refused = refuse("find", lost_with(found, dir_, start, Glob::shell))) {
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

    Found unseen(std::string_view what) const {
        const auto mine = lost_with(work_, work_.root, {}, Glob::pathspec);
        if (mine.empty()) {
            return std::nullopt; // nothing of the user's to lose
        }
        return Redirect{std::format(
            "refused: lol cannot see which files this {} would hit, and {} held the user's "
            "uncommitted work before this request. Name the files literally, only ones this run "
            "made.",
            what,
            mine.front())};
    }

    Found refuse(std::string_view what, const std::vector<std::string>& files) const {
        if (files.empty()) {
            return std::nullopt;
        }
        const auto keep = shell_word((where_.scratch / kKeptDir).string());
        if (!work_.incomplete.empty()) {
            return Redirect{std::format(
                "refused: {} may lose the user's uncommitted work: lol could not record what was "
                "there before this request ({}). Leave files this run did not make as they are. "
                "To get one out of the way, move it: `mkdir -p {} && mv -n <file> {}/`.",
                what,
                work_.incomplete,
                keep,
                keep)};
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
        return Redirect{std::format(
            "refused: {} would lose the user's uncommitted work, there since before this request: "
            "{}. It is not this run's to undo, whatever a check or a gap says: leave it, and say "
            "so in the report. To remove what this run made, name those files. Only when the "
            "user's own words ask for this, move it out of the way first, in a call of its own, "
            "and say "
            "in the report where it is now:\n"
            "mkdir -p {} && mv -n{} {}/",
            what,
            named,
            keep,
            moved,
            keep)};
    }

    const Where& where_;
    const UserWork& work_;
    std::filesystem::path dir_;
    std::error_code ignored_;
};

Verdict inspect_one(std::string_view command, const Where& where, int depth) {
    const auto parsed = parse_commands(command);
    const auto& commands = parsed.commands;
    for (std::size_t at = 0; at < commands.size(); ++at) {
        const auto& w = commands[at];
        const auto i = command_index(w);
        if (depth < 3 && i + 2 < w.size()) {
            const auto shell = basename(w[i]);
            if ((shell == "bash" || shell == "sh" || shell == "zsh") && w[i + 1] == "-c") {
                if (auto v = inspect_one(w[i + 2], where, depth + 1); !allowed(v)) {
                    return v;
                }
            }
        }
        if (auto r = check_gh(parsed, at)) {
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
    if (auto r = check_poll(commands)) {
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

// Calls on_line for every added/removed line and on_file for every file the diff touches.
// Hunk line counts are tracked, so an added "++ x" or a removed "-- sql comment" inside a hunk is
// never mistaken for a file header.
template <typename OnLine, typename OnFile>
void walk_diff(std::string_view diff, OnLine on_line, OnFile on_file) {
    FileHeader file;
    bool have_file = false;
    std::uint64_t next_new = 0;
    std::uint64_t old_left = 0;
    std::uint64_t new_left = 0;
    auto flush = [&] {
        if (have_file) {
            on_file(file);
        }
        file = {};
        have_file = false;
    };
    while (!diff.empty()) {
        const auto nl = diff.find('\n');
        auto line = diff.substr(0, nl);
        diff = nl == std::string_view::npos ? std::string_view{} : diff.substr(nl + 1);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (old_left > 0 || new_left > 0) {
            const char k = line.empty() ? ' ' : line.front();
            const auto text = line.empty() ? line : line.substr(1);
            if (k == '+') {
                on_line(DiffLine{.file = file.path, .line = next_new++, .kind = '+', .text = text});
                new_left -= new_left > 0 ? 1 : 0;
            } else if (k == '-') {
                on_line(DiffLine{.file = file.path, .line = 0, .kind = '-', .text = text});
                old_left -= old_left > 0 ? 1 : 0;
            } else if (k == ' ') {
                ++next_new;
                new_left -= new_left > 0 ? 1 : 0;
                old_left -= old_left > 0 ? 1 : 0;
            }
            continue; // "\\ No newline at end of file" and friends
        }
        if (line.starts_with("diff --git ")) {
            flush();
            const bool quoted = line.ends_with('"');
            const auto b = line.rfind(quoted ? " \"b/" : " b/");
            file.path = b == std::string_view::npos
                            ? std::string()
                            : git_path(quoted ? "\"" + std::string(line.substr(b + 4))
                                              : std::string(line.substr(b + 3)));
            have_file = true;
        } else if (line.starts_with("+++ ")) {
            auto field = line.substr(4);
            if (field.ends_with('\t')) {
                field.remove_suffix(1); // git ends an unquoted path holding a space with a tab
            }
            auto p = git_path(field);
            if (p == "/dev/null") {
                file.deleted = true;
            } else {
                if (p.starts_with("b/")) {
                    p.erase(0, 2);
                }
                file.path = std::move(p);
                have_file = true;
            }
        } else if (line.starts_with("deleted file mode")) {
            file.deleted = true;
        } else if (line.starts_with("@@ -")) {
            const auto space = line.find(' ', 4);
            const auto plus = line.find(" +", 3);
            if (space == std::string_view::npos || plus == std::string_view::npos) {
                continue;
            }
            const auto end_plus = line.find(' ', plus + 2);
            const auto old_range = hunk_range(line.substr(4, space - 4));
            const auto new_range = hunk_range(line.substr(plus + 2, end_plus - (plus + 2)));
            next_new = new_range.first;
            old_left = old_range.second;
            new_left = new_range.second;
        }
    }
    flush();
}

struct Shape {
    std::string_view kind;
    boost::regex re;
    bool needs_mixed_body; // a random-looking body: letters and digits
    std::size_t prefix_len;
};

const std::vector<Shape>& shapes() {
    static const std::vector<Shape> table = [] {
        std::vector<Shape> s;
        s.push_back(Shape{.kind = "Anthropic API key",
                          .re = boost::regex(R"(\bsk-ant-[A-Za-z0-9_\-]{20,})"),
                          .needs_mixed_body = true,
                          .prefix_len = 7});
        s.push_back(Shape{.kind = "OpenRouter API key",
                          .re = boost::regex(R"(\bsk-or-(?:v1-)?[A-Za-z0-9_\-]{20,})"),
                          .needs_mixed_body = true,
                          .prefix_len = 6});
        s.push_back(Shape{.kind = "OpenAI-style API key",
                          .re = boost::regex(R"(\bsk-(?!ant-|or-)(?:proj-)?[A-Za-z0-9_\-]{20,})"),
                          .needs_mixed_body = true,
                          .prefix_len = 3});
        s.push_back(Shape{.kind = "live API key",
                          .re = boost::regex(R"(\bmar_live_[A-Za-z0-9]{16,})"),
                          .needs_mixed_body = true,
                          .prefix_len = 9});
        s.push_back(Shape{.kind = "GitHub token",
                          .re = boost::regex(R"(\bgh[pousr]_[A-Za-z0-9]{36,})"),
                          .needs_mixed_body = true,
                          .prefix_len = 4});
        s.push_back(Shape{.kind = "GitHub token",
                          .re = boost::regex(R"(\bgithub_pat_[A-Za-z0-9_]{22,})"),
                          .needs_mixed_body = true,
                          .prefix_len = 11});
        s.push_back(Shape{.kind = "AWS access key id",
                          .re = boost::regex(R"(\bAKIA[0-9A-Z]{16}\b)"),
                          .needs_mixed_body = true,
                          .prefix_len = 4});
        s.push_back(Shape{.kind = "Slack token",
                          .re = boost::regex(R"(\bxox[baprs]-[A-Za-z0-9\-]{10,})"),
                          .needs_mixed_body = true,
                          .prefix_len = 5});
        s.push_back(Shape{.kind = "PEM private key",
                          .re = boost::regex(R"(-----BEGIN (?:[A-Z0-9]+ )*PRIVATE KEY-----)"),
                          .needs_mixed_body = false,
                          .prefix_len = 0});
        return s;
    }();
    return table;
}

bool random_looking(std::string_view body) {
    const bool digit = std::ranges::any_of(
        body, [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
    const bool alpha = std::ranges::any_of(
        body, [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; });
    const auto distinct = [&] {
        std::bitset<256> seen;
        std::size_t n = 0;
        for (const char c : body) {
            const auto i = static_cast<unsigned char>(c);
            n += seen.test(i) ? 0UZ : 1UZ;
            seen.set(i);
        }
        return n;
    }();
    return digit && alpha && distinct >= 8;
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
    return suffix != "example" && suffix != "sample" && suffix != "template" && suffix != "dist";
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

Verdict inspect_command(std::string_view command, const Where& where) {
    if (auto v = inspect_one(command, where, 0); !allowed(v) || where.user_work == nullptr) {
        return v;
    }
    if (auto refused = Keeper(where, *where.user_work).check(command, where.cwd, 0)) {
        return *refused;
    }
    return Allow{};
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

std::string shell_line(const std::vector<Words>& commands) {
    std::string out;
    for (const auto& w : commands) {
        out += out.empty() ? "" : " && ";
        std::string line;
        for (const auto& word : w) {
            line += line.empty() ? "" : " ";
            line += shell_word(word);
        }
        out += line;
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

// Loops, conditionals, pipes, subshells and redirections make a re-quoted split unreliable.
bool plain_sequence(std::string_view command, const std::vector<Words>& commands) {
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
    if (command.find_first_of("|`(<>") != std::string_view::npos) {
        return false;
    }
    return std::ranges::none_of(commands, [](const Words& w) {
        return !w.empty() && std::ranges::find(kKeywords, w[0]) != kKeywords.end();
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

bool has_any(const Words& args, std::initializer_list<std::string_view> options) {
    return std::ranges::any_of(
        args, [&](const std::string& a) { return std::ranges::contains(options, a); });
}

// The words of a command without its redirections.
Words without_redirections(const Words& w) {
    Words out;
    for (std::size_t i = 0; i < w.size(); ++i) {
        const auto op = w[i].find_first_not_of("0123456789");
        if (op == std::string::npos || w[i][op] != '>') {
            out.push_back(w[i]);
        } else if (w[i].find_first_not_of('>', op) == std::string::npos && !w[i].empty()) {
            ++i; // `> file`: the next word is its target
        }
    }
    return out;
}

// The index command `g` as it can be replayed on a copy of the index; nothing when it does more
// than that, or when only the shell knows its arguments.
std::optional<IndexCommand> index_command(const GitCall& g, const std::vector<bool>& expands) {
    const bool hidden =
        std::ranges::contains(expands, true) || std::ranges::any_of(g.args, [](const auto& a) {
            return a.starts_with('~') || a.contains('{') || a.starts_with("--pathspec-from-file");
        });
    if (hidden) {
        return std::nullopt;
    }
    IndexCommand out{.dir = g.dir, .args = {g.sub}};
    const auto with_args = [&] {
        out.args.insert(out.args.end(), g.args.begin(), g.args.end());
        return out;
    };
    if (g.sub == "add" &&
        !has_any(g.args, {"-p", "--patch", "-i", "--interactive", "-e", "--edit"})) {
        return with_args();
    }
    if (g.sub == "rm") {
        out.args.emplace_back("--cached"); // the copy has no files of its own to delete
        return with_args();
    }
    if (g.sub == "restore" && has_any(g.args, {"--staged", "-S"}) &&
        !has_any(g.args, {"--worktree", "-W", "-p", "--patch"})) {
        return with_args();
    }
    // Of paths only: anything else may move the branch or the files.
    if (g.sub == "reset") {
        const auto first = std::ranges::find_if(g.args, [](const std::string& a) {
            return a != "-q" && a != "--quiet" && a != "HEAD";
        });
        if (first == g.args.end() || *first == "--") {
            return with_args();
        }
    }
    return std::nullopt;
}

// Only reads, or only takes files away: nothing a later commit could pick up.
bool adds_nothing(const Words& w, const std::filesystem::path& dir) {
    static constexpr std::array<std::string_view, 21> kPrograms{
        "echo", "printf", "true", ":",    "pwd", "ls",    "cat",   "head",  "tail", "wc",    "grep",
        "test", "[",      "date", "exit", "set", "sleep", "mkdir", "rmdir", "rm",   "unlink"};
    static constexpr std::array<std::string_view, 12> kGit{"status",
                                                           "diff",
                                                           "log",
                                                           "show",
                                                           "rev-parse",
                                                           "ls-files",
                                                           "describe",
                                                           "blame",
                                                           "branch",
                                                           "remote",
                                                           "config",
                                                           "fetch"};
    if (const auto g = git_call(w, dir)) {
        // A new branch here: the files and the index stay as they are.
        const bool new_branch =
            g->args.size() == 2 && ((g->sub == "checkout" && g->args[0] == "-b") ||
                                    (g->sub == "switch" && g->args[0] == "-c"));
        return new_branch || std::ranges::contains(kGit, g->sub);
    }
    const auto i = command_index(w);
    // Nothing but assignments, or the rest of a `2>&1`, which the split cut at its `&`.
    return i >= w.size() || w[i].find_first_not_of("0123456789") == std::string::npos ||
           std::ranges::contains(kPrograms, w[i]);
}

// Another repository or index than the one lol looks at.
bool points_elsewhere(const Words& w) {
    static constexpr std::array<std::string_view, 5> kNames{
        "GIT_DIR=", "GIT_WORK_TREE=", "GIT_INDEX_FILE=", "--git-dir", "--work-tree"};
    const auto named = [](const std::string& a) {
        return std::ranges::any_of(kNames, [&](std::string_view n) {
            return a.starts_with(n) &&
                   (n.ends_with('=') || a.size() == n.size() || a[n.size()] == '=');
        });
    };
    const bool prefixed =
        std::any_of(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(command_index(w)), named);
    return prefixed || (git_call(w, {}) && std::ranges::any_of(w, named));
}

} // namespace

CommitPlan commit_plan(std::string_view command, const std::filesystem::path& cwd) {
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
        plan.refusal = "not run: lol checks a commit for secrets before it runs, and one run "
                       "through another command (`bash -c`, `eval`, `xargs`, `-exec`) cannot be "
                       "checked. Run `git commit …` directly.";
        return plan;
    }
    if (commits.size() > 1) {
        plan.refusal = "not run: lol checks a commit for secrets before it runs, and a second one "
                       "in the same call cannot be checked yet. Run each `git commit`, with its "
                       "own `git add`, in its own bash call.";
        return plan;
    }
    const auto at = commits.front();
    const auto& commit = commands[at];
    if (std::any_of(commands.begin(),
                    commands.begin() + static_cast<std::ptrdiff_t>(at) + 1,
                    points_elsewhere)) {
        plan.refusal =
            "not run: this commit points git at another repository (--git-dir, --work-tree, "
            "GIT_DIR or GIT_INDEX_FILE), so lol cannot check it for secrets first. `cd` to that "
            "repository and run plain `git commit …`.";
        return plan;
    }
    // Every command before the commit, until one whose effect on it cannot be known.
    auto dir = cwd;
    std::optional<std::size_t> unknown;
    for (std::size_t k = 0; k < at; ++k) {
        const auto words = without_redirections(commands[k]);
        if (literal_cd(words) && !parsed.subshell) {
            const std::filesystem::path d(words[1]);
            dir = (d.is_absolute() ? d : dir / d).lexically_normal();
            continue;
        }
        const auto g = git_call(words, dir);
        auto staged = g ? index_command(*g, parsed.expands[k]) : std::nullopt;
        if (parsed.writes[k] || (!staged && !adds_nothing(words, dir))) {
            unknown = k;
        } else if (staged) {
            plan.staging.push_back(std::move(*staged));
        }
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
    if (!unknown) {
        return plan;
    }
    // A redirection that matters is shown as typed; any other (`2>&1`) only gets in the way.
    std::string shown;
    if (parsed.writes[*unknown]) {
        for (const auto& word : commands[*unknown]) {
            shown += (shown.empty() ? "" : " ") + word;
        }
    } else {
        shown = shell_line({without_redirections(commands[*unknown])});
    }
    const auto why = std::format("not run: lol checks a commit for secrets before it runs, and "
                                 "`{}` may change what it holds.",
                                 shown);
    if (!plain_sequence(command, commands)) {
        plan.refusal = std::format("{} Run everything up to it in one bash call and the rest, from "
                                   "`git add` on, in the next (the cwd carries over).",
                                   why);
        return plan;
    }
    const auto cut = commands.begin() + static_cast<std::ptrdiff_t>(*unknown) + 1;
    plan.refusal = std::format("{} Run these as separate bash calls, in order (the cwd carries "
                               "over):\n  1. {}\n  2. {}",
                               why,
                               shell_line({commands.begin(), cut}),
                               shell_line({cut, commands.end()}));
    return plan;
}

std::vector<SecretHit> scan_diff(std::string_view unified_diff) {
    std::vector<SecretHit> hits;
    auto add = [&hits](std::string_view file, std::uint64_t line, std::string_view kind) {
        const bool dup = std::ranges::any_of(hits, [&](const SecretHit& h) {
            return h.file == file && h.line == line && h.kind == kind;
        });
        if (!dup) {
            hits.push_back(
                SecretHit{.file = std::string(file), .line = line, .kind = std::string(kind)});
        }
    };
    walk_diff(
        unified_diff,
        [&](const DiffLine& added) {
            if (added.kind != '+') {
                return;
            }
            for (const auto& s : shapes()) {
                boost::cmatch m;
                const char* begin = added.text.data();
                const char* end = begin + added.text.size();
                while (boost::regex_search(begin, end, m, s.re)) {
                    const std::string_view match(m[0].first,
                                                 static_cast<std::size_t>(m[0].length()));
                    if (!s.needs_mixed_body || random_looking(match.substr(s.prefix_len))) {
                        add(added.file, added.line, s.kind);
                        break;
                    }
                    begin = m[0].second;
                }
            }
        },
        [&](const FileHeader& f) {
            if (!f.deleted && env_file(f.path)) {
                add(f.path, 0, ".env file");
            }
        });
    return hits;
}

Verdict check_commit_diff(std::string_view unified_diff) {
    const auto hits = scan_diff(unified_diff);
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

std::optional<std::string> scan_public_text(std::string_view text) {
    // A home dir with a real user name; CI and doc placeholders (/home/runner, /home/user) pass.
    static const boost::regex home_re(R"((?:^|[^A-Za-z0-9_.-])/(?:home|Users)/([A-Za-z0-9_.-]+))");
    static const boost::regex scratch_re(R"(/tmp/claude-[0-9]+/)");
    static constexpr std::array<std::string_view, 5> kPlaceholder{
        "runner", "user", "app", "you", "me"};
    std::size_t n = 0;
    for (const auto line : std::views::split(text, '\n')) {
        ++n;
        const std::string_view l(line.begin(), line.end());
        const char* b = l.data();
        const char* e = b + l.size();
        for (const auto& sh : shapes()) {
            boost::cmatch m;
            for (const char* from = b; boost::regex_search(from, e, m, sh.re); from = m[0].second) {
                const std::string_view match(m[0].first, static_cast<std::size_t>(m[0].length()));
                if (!sh.needs_mixed_body || random_looking(match.substr(sh.prefix_len))) {
                    return std::format("refused: line {} holds a secret ({}); remove it and send "
                                       "again",
                                       n,
                                       sh.kind);
                }
            }
        }
        boost::cmatch m;
        for (const char* from = b; boost::regex_search(from, e, m, home_re); from = m[0].second) {
            if (std::ranges::find(kPlaceholder, std::string_view(m[1].first, m[1].second)) ==
                kPlaceholder.end()) {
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

std::expected<void, std::string> ensure_git_excludes(const std::filesystem::path& repo_root) {
    auto git = repo_root / ".git";
    std::error_code ec;
    std::filesystem::path common;
    if (std::filesystem::is_directory(git, ec)) {
        common = git;
    } else if (std::filesystem::is_regular_file(git, ec)) {
        auto f = tools::read_file(git);
        if (!f) {
            return std::unexpected(f.error());
        }
        if (!f->starts_with("gitdir:")) {
            return std::unexpected(std::format("{}: not a gitdir file", git.string()));
        }
        std::string d = f->substr(7);
        std::erase_if(d, [](char c) { return c == '\n' || c == '\r'; });
        d.erase(0, d.find_first_not_of(' '));
        std::filesystem::path gd(d);
        gd = gd.is_absolute() ? gd : repo_root / gd;
        common = gd;
        if (auto c = tools::read_file(gd / "commondir")) {
            std::string cd = *c;
            std::erase_if(cd, [](char ch) { return ch == '\n' || ch == '\r'; });
            const std::filesystem::path cp(cd);
            common = (cp.is_absolute() ? cp : gd / cp).lexically_normal();
        }
    } else {
        return std::unexpected(std::format("{}: not a git repository", repo_root.string()));
    }
    const auto info = common / "info";
    std::filesystem::create_directories(info, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", info.string(), ec.message()));
    }
    const auto exclude = info / "exclude";
    std::string text;
    if (std::filesystem::exists(exclude, ec)) {
        auto r = tools::read_file(exclude);
        if (!r) {
            return std::unexpected(r.error());
        }
        text = std::move(*r);
    }
    auto has = [&text](std::string_view entry) {
        std::string_view rest = text;
        while (!rest.empty()) {
            const auto nl = rest.find('\n');
            auto row = rest.substr(0, nl);
            while (!row.empty() && (row.back() == ' ' || row.back() == '\r')) {
                row.remove_suffix(1);
            }
            if (row == entry) {
                return true;
            }
            rest = nl == std::string_view::npos ? std::string_view{} : rest.substr(nl + 1);
        }
        return false;
    };
    const auto before = text.size();
    for (const std::string_view entry : {"tmp/lol/", ".claude/worktrees/"}) {
        if (!has(entry)) {
            if (!text.empty() && text.back() != '\n') {
                text += '\n';
            }
            text += entry;
            text += '\n';
        }
    }
    if (text.size() == before) {
        return {};
    }
    return tools::write_atomic(exclude, text);
}

} // namespace lol::guards
