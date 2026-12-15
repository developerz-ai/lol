#include "lol/guards/guards.hpp"

#include "lol/tools/fs.hpp"

#include <boost/regex.hpp>

#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <charconv>
#include <format>
#include <map>
#include <system_error>
#include <utility>

namespace lol::guards {

namespace {

using Words = std::vector<std::string>;

// ---- shell-ish tokenising ------------------------------------------------------------------
// Splits a command line into simple commands (at ; & | && || newlines, $( ) and backticks), each
// a list of words with quotes removed. Not a shell parser: enough to see what a command runs.
std::vector<Words> simple_commands(std::string_view text) {
    std::vector<Words> out;
    Words words;
    std::string word;
    bool in_word = false;
    auto end_word = [&] {
        if (in_word) {
            words.push_back(std::exchange(word, {}));
            in_word = false;
        }
    };
    auto end_command = [&] {
        end_word();
        if (!words.empty()) {
            out.push_back(std::exchange(words, {}));
        }
    };
    char quote = 0;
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
                end_command();
            } else {
                word.push_back(c);
                in_word = true;
            }
            break;
        case ';':
        case '&':
        case '|':
        case '\n':
        case '`':
        case '(':
        case ')':
            end_command();
            break;
        default:
            word.push_back(c);
            in_word = true;
            break;
        }
    }
    end_command();
    return out;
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
            continue; // trailing slash
        }
        if (pi == p.end() || *pi != *di) {
            return false;
        }
    }
    return true;
}

std::optional<Redirect> check_worktree(const GitCall& g, const Where& where) {
    if (g.sub != "worktree" || g.args.empty() || g.args.front() != "add" ||
        where.repo_root.empty()) {
        return std::nullopt;
    }
    static constexpr std::array<std::string_view, 3> kWithValue{"-b", "-B", "--reason"};
    std::string branch;
    std::optional<std::string> path;
    for (std::size_t i = 1; i < g.args.size(); ++i) {
        const auto& a = g.args[i];
        if (std::ranges::find(kWithValue, a) != kWithValue.end() && i + 1 < g.args.size()) {
            if (a == "-b" || a == "-B") {
                branch = g.args[i + 1];
            }
            ++i;
        } else if (!a.starts_with("-") && !path) {
            path = a;
        }
    }
    if (!path) {
        return std::nullopt; // git itself reports the missing path
    }
    std::filesystem::path p(*path);
    p = (p.is_absolute() ? p : g.dir / p).lexically_normal();
    const auto home = (where.repo_root / ".claude" / "worktrees").lexically_normal();
    if (under(p, home) && p != home) {
        return std::nullopt;
    }
    const auto name = p.filename().empty() ? std::string("work") : p.filename().string();
    return Redirect{std::format(
        "refused: worktrees live under {}/ (sibling or elsewhere checkouts are never cleaned up). "
        "Run instead: git worktree add .claude/worktrees/{} -b {}",
        home.string(),
        name,
        branch.empty() ? name : branch)};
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

std::string read_head_branch(const std::filesystem::path& repo_root) {
    if (repo_root.empty()) {
        return {};
    }
    auto git = repo_root / ".git";
    std::error_code ec;
    if (std::filesystem::is_regular_file(git, ec)) {
        auto f = tools::read_file(git);
        if (!f || !f->starts_with("gitdir:")) {
            return {};
        }
        std::string d = f->substr(7);
        std::erase_if(d, [](char c) { return c == '\n' || c == '\r'; });
        const auto first = d.find_first_not_of(' ');
        const std::filesystem::path gd(first == std::string::npos ? std::string()
                                                                  : d.substr(first));
        git = gd.is_absolute() ? gd : repo_root / gd;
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
    Words positional;
    for (std::size_t i = 0; i < g.args.size(); ++i) {
        const auto& a = g.args[i];
        if (a == "--force" || a.starts_with("--force-with-lease") || a == "--force-if-includes") {
            force_flag = force_flag || a != "--force-if-includes";
        } else if ((a == "-o" || a == "--push-option" || a == "--repo" || a == "--receive-pack" ||
                    a == "--exec") &&
                   i + 1 < g.args.size()) {
            ++i;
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
    if (positional.size() <= 1) {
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
    bool in_loop = false;
    bool slept = false;
    for (const auto& w : commands) {
        const auto i = command_index(w);
        if (i < w.size() && basename(w[i]) == "watch") {
            return Redirect{std::string(kAdvice)};
        }
        // a loop keyword may sit behind skipped keywords too
        for (const auto& word : w) {
            if (word == "while" || word == "until" || word == "for") {
                in_loop = true;
            } else if (in_loop && word == "sleep") {
                slept = true;
            } else if (in_loop && word == "done" && slept) {
                return Redirect{std::string(kAdvice)};
            }
        }
    }
    return std::nullopt;
}

Verdict inspect_one(std::string_view command, const Where& where, int depth) {
    const auto commands = simple_commands(command);
    for (const auto& w : commands) {
        const auto i = command_index(w);
        if (depth < 3 && i + 2 < w.size()) {
            const auto shell = basename(w[i]);
            if ((shell == "bash" || shell == "sh" || shell == "zsh") && w[i + 1] == "-c") {
                if (auto v = inspect_one(w[i + 2], where, depth + 1); !allowed(v)) {
                    return v;
                }
            }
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
            const auto b = line.rfind(" b/");
            file.path =
                b == std::string_view::npos ? std::string() : std::string(line.substr(b + 3));
            have_file = true;
        } else if (line.starts_with("+++ ")) {
            auto p = line.substr(4);
            if (p == "/dev/null") {
                file.deleted = true;
            } else {
                if (p.starts_with("b/")) {
                    p.remove_prefix(2);
                }
                file.path = std::string(p);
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

Verdict inspect_command(std::string_view command, const Where& where) {
    return inspect_one(command, where, 0);
}

CommitScope commit_scope(std::string_view command) {
    auto scope = CommitScope::none;
    for (const auto& w : simple_commands(command)) {
        const auto g = git_call(w, {});
        if (!g || g->sub != "commit") {
            continue;
        }
        auto this_scope = CommitScope::staged;
        for (const auto& a : g->args) {
            if (a == "--all") {
                this_scope = CommitScope::all;
            } else if (a.starts_with("-") && !a.starts_with("--")) {
                for (const char c : std::string_view(a).substr(1)) {
                    if (c == 'a') {
                        this_scope = CommitScope::all;
                        break;
                    }
                    if (std::string_view("mFCctu").contains(c)) {
                        break; // the rest is this option's value
                    }
                }
            }
        }
        if (this_scope == CommitScope::all || scope == CommitScope::none) {
            scope = this_scope;
        }
    }
    return scope;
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
                    out.push_back(
                        Loosening{.file = file, .line = dl.line, .what = std::string(mk.what)});
                    break;
                }
            }
            if (auto c = coverage(dl.text)) {
                if (const auto it = removed.find(c->first);
                    it != removed.end() && c->second < it->second) {
                    out.push_back(
                        Loosening{.file = file,
                                  .line = dl.line,
                                  .what = std::format("coverage floor lowered ({} {} → {})",
                                                      c->first,
                                                      it->second,
                                                      c->second)});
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
