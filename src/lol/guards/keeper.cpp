#include "lol/guards/keeper.hpp"

#include "lol/guards/expand.hpp"
#include "lol/guards/find_names.hpp"
#include "lol/guards/git.hpp"
#include "lol/guards/shell.hpp"
#include "lol/guards/xargs_line.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

// What stands in a line for git's own answers (places_named), and for what only the shell knows:
// variables of no shell.
constexpr std::string_view kTopLevel = "LOL_GIT_TOPLEVEL";
constexpr std::string_view kGitDir = "LOL_GIT_DIR";
constexpr std::string_view kUnknown = "$LOL_UNKNOWN";

// `line` with each `$(…)` and backtick pair that only asks where it is as a variable:
// `rm -rf "$(git rev-parse --show-toplevel)/.git"` names the repository like `rm -rf .git` does.
// Any other one makes its word unknown, also where the parser cuts it off (`rm -rf $(pwd)/$(x)`).
std::string places_named(std::string_view line) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 6> kAsked{{
        {"pwd", "PWD"},
        {"pwd -P", "PWD"},
        {"git rev-parse --show-toplevel", kTopLevel},
        {"git rev-parse --git-dir", kGitDir},
        {"git rev-parse --absolute-git-dir", kGitDir},
        {"git rev-parse --git-common-dir", kGitDir},
    }};
    static constexpr std::string_view kBlank = " \t\n";
    constexpr std::string_view kQuiet = "2>/dev/null";
    const auto trimmed = [](std::string_view s) {
        s.remove_prefix(std::min(s.find_first_not_of(kBlank), s.size()));
        return s.substr(0, s.find_last_not_of(kBlank) + 1);
    };
    std::string out;
    bool ticked = false; // between two backticks of another command
    while (!line.empty()) {
        const auto at = std::min({line.find("$("), line.find('`'), line.size()});
        out += line.substr(0, at);
        line.remove_prefix(at);
        if (line.empty()) {
            break;
        }
        const std::size_t open = line.front() == '$' ? 2 : 1;
        const auto close = line.find(open == 2 ? ')' : '`', open);
        auto asks = ticked || close == std::string_view::npos
                        ? std::string_view()
                        : trimmed(line.substr(open, close - open));
        if (asks.ends_with(kQuiet)) {
            asks = trimmed(asks.substr(0, asks.size() - kQuiet.size()));
        }
        const auto* const known =
            std::ranges::find(kAsked, asks, [](const auto& a) { return a.first; });
        if (known != kAsked.end()) {
            out += std::format("${{{}}}", known->second);
            line.remove_prefix(close + 1);
            continue;
        }
        ticked = ticked != (open == 1);
        if (open == 2 || ticked) {
            out += kUnknown;
        }
        out += line.substr(0, open);
        line.remove_prefix(open);
    }
    return out;
}

// What `name` holds for a shell that stands in `dir`: `PWD`, and the two of places_named. nullopt:
// another name, no repository, or a worktree's `.git`, a file that points elsewhere.
std::optional<std::string> place(std::string_view name, const std::filesystem::path& dir) {
    if (name == "PWD") {
        return dir.string();
    }
    if (name != kTopLevel && name != kGitDir) {
        return std::nullopt;
    }
    std::error_code ec;
    for (auto at = dir;; at = at.parent_path()) {
        const auto git = at / ".git";
        const bool whole = std::filesystem::exists(git / "HEAD", ec); // git goes past an empty one
        if (whole || std::filesystem::is_regular_file(git, ec)) {
            return name == kTopLevel ? std::optional(at.string())
                   : whole           ? std::optional(git.string())
                                     : std::nullopt;
        }
        if (at == at.parent_path()) {
            return std::nullopt;
        }
    }
}

// One command line, checked against what was uncommitted when the request started. Where it cannot
// tell what a command would hit, it refuses: asking again by name costs a call, the other mistake
// costs the user's work.
class Keeper {
public:
    // `sure`: a second look at a line that may run. Nothing in it is a guess: a word that only the
    // shell knows, and what stands behind a `cd` to one, are passed over.
    Keeper(const Where& where, const UserWork& work, bool sure = false)
        : where_(where), work_(work), sure_(sure) {}

    [[nodiscard]] std::optional<Redirect> check(std::string_view command,
                                                const Parsed& parsed,
                                                const std::filesystem::path& cwd,
                                                int depth) {
        const auto outer = std::exchange(variables_, variables_of(parsed, cwd));
        auto refused = check_all(command, parsed, cwd, depth);
        variables_ = outer;
        return refused;
    }

private:
    using Found = std::optional<Redirect>;
    // What a variable may hold; nullopt: something only the shell knows.
    using Variables = std::map<std::string, std::optional<Words>, std::less<>>;

    // A `"$(…)"` of the line that is being read: a subshell, which knows the line's variables.
    Found check_inside(std::string_view command,
                       const Parsed& parsed,
                       const std::filesystem::path& cwd,
                       int depth) {
        const auto outer = variables_;
        for (const auto& [name, values] : variables_of(parsed, cwd)) {
            add(variables_, name, values);
        }
        auto refused = check_all(command, parsed, cwd, depth);
        variables_ = outer;
        return refused;
    }

    // One more value `name` may hold.
    static void add(Variables& known, const std::string& name, const std::optional<Words>& values) {
        const auto [at, fresh] = known.try_emplace(name, values);
        if (fresh) {
            return;
        }
        if (!at->second || !values) {
            at->second.reset();
        } else {
            at->second->insert(at->second->end(), values->begin(), values->end());
        }
    }

    Found check_all(std::string_view command,
                    const Parsed& parsed,
                    const std::filesystem::path& cwd,
                    int depth) {
        std::vector<std::filesystem::path> dirs{cwd}; // where the next command may run
        std::vector<std::filesystem::path> stayed;    // and where, had a `cd` been skipped
        for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
            if (at > 0 && parsed.links[at - 1] != Link::and_then) {
                dirs.insert(dirs.end(), stayed.begin(), stayed.end());
                stayed.clear();
            }
            const auto inside = parse_commands(depth < 3 ? parsed.inside[at] : std::string());
            for (const auto& dir : dirs) {
                dir_ = std::filesystem::weakly_canonical(dir, ignored_);
                if (const auto here = dir_; !inside.commands.empty()) {
                    if (auto refused = check_inside(parsed.inside[at], inside, here, depth + 1)) {
                        return refused;
                    }
                    dir_ = here;
                }
                if (auto refused = env_written_over(parsed.redirects[at])) {
                    return refused;
                }
            }
            const auto& line = parsed.commands[at];
            const auto i = command_index(line);
            if (i >= line.size()) {
                continue;
            }
            const Words w(line.begin() + static_cast<std::ptrdiff_t>(i), line.end());
            const auto name = basename(w.front());
            if (name == "cd" || name == "pushd") {
                if (cd_may_not_last(parsed, at) || name == "pushd") { // which a popd takes back
                    stayed.insert(stayed.end(), dirs.begin(), dirs.end());
                }
                change_dir(w, parsed.nested || cd_may_be_left_out(parsed, at), dirs);
                continue;
            }
            const Words args(w.begin() + 1, w.end());
            const auto line_in_it = depth < 3 ? inner_line(parsed, at, i) : std::string();
            const auto inner = parse_commands(line_in_it);
            for (const auto& dir : dirs) {
                // The shell remembers the links it came through, the kernel does not.
                dir_ = std::filesystem::weakly_canonical(dir, ignored_);
                if (const auto here = dir_; !inner.commands.empty()) {
                    if (auto refused = check(line_in_it, inner, here, depth + 1)) {
                        return refused;
                    }
                }
                // `rm $(…)`: the words come from another command.
                const bool spliced =
                    std::ranges::any_of(std::views::iota(i, line.size()), [&](std::size_t k) {
                        return parsed.expands[at][k] &&
                               line[k].find_first_of("$`") == std::string::npos;
                    });
                if (name == "xargs") {
                    if (auto refused = xargs(args, fed_by(parsed, at))) {
                        return refused;
                    }
                } else if (auto refused = one(command, name, w, args, spliced)) {
                    return refused;
                }
                // `git show HEAD:x > x` puts back what was committed: a revert by another name.
                // Any other `>` writes the file as the run means to, like the write tool.
                const auto g = git_in(w);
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

    // The value of `root=$PWD`, `git=$(git rev-parse --show-toplevel)/.git` in a shell in `cwd`.
    // nullopt: it holds anything else that the shell expands.
    static std::optional<Words> placed(std::string_view value, const std::filesystem::path& cwd) {
        const bool braced = value.starts_with("${");
        if (!braced && !value.starts_with('$')) {
            return std::nullopt;
        }
        value.remove_prefix(braced ? 2 : 1);
        const auto end = std::min(value.find_first_of(braced ? "}" : "/"), value.size());
        std::error_code ec;
        auto at = place(value.substr(0, end), std::filesystem::weakly_canonical(cwd, ec));
        value.remove_prefix(std::min(end + (braced ? 1 : 0), value.size()));
        if (ec || !at || value.find_first_of("$`") != std::string_view::npos) {
            return std::nullopt;
        }
        return Words{*at + std::string(value)};
    }

    // The variables the line sets itself: `f=out.txt`, `for f in a b`. Set twice: any of them.
    [[nodiscard]] Variables variables_of(const Parsed& parsed,
                                         const std::filesystem::path& cwd) const {
        Variables out;
        bool moved = false; // a `cd` came before: where the shell stands is not known here
        const auto set = [&out](const std::string& name, const std::optional<Words>& values) {
            add(out, name, values);
        };
        for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
            const auto& w = parsed.commands[at];
            const auto& expands = parsed.expands[at];
            const auto i = command_index(w);
            moved = moved || (i < w.size() && (w[i] == "cd" || w[i] == "pushd" || w[i] == "popd"));
            const bool sets = i < w.size() && (w[i] == "export" || w[i] == "readonly" ||
                                               w[i] == "local" || w[i] == "declare");
            for (std::size_t k = 0; k < (sets ? w.size() : i); ++k) {
                if (const auto eq = w[k].find('='); is_assignment(w[k])) {
                    const auto value = w[k].substr(eq + 1);
                    set(w[k].substr(0, eq),
                        !expands[k]       ? std::optional(Words{value})
                        : !sure_ || moved ? std::nullopt
                                          : placed(value, cwd));
                }
            }
            if (i + 2 < w.size() && w[i] == "for" && w[i + 2] == "in") {
                const auto from = static_cast<std::ptrdiff_t>(i);
                const bool literal = std::ranges::none_of(
                    std::views::iota(i + 2, w.size()), [&](std::size_t k) { return expands[k]; });
                set(w[i + 1],
                    literal ? std::optional(Words(w.begin() + from + 3, w.end())) : std::nullopt);
            } else if (i + 1 < w.size() && (w[i] == "read" || w[i] == "while")) {
                for (const auto& name : w) { // `while read -r f`
                    set(name, std::nullopt);
                }
            }
        }
        return out;
    }

    // `word` with each `$NAME` and `${NAME}` in it replaced by what it holds: by the line itself,
    // else in the environment the shell gets from lol. nullopt: any other expansion, or unknown.
    [[nodiscard]] std::optional<Words> expanded(std::string_view word) const {
        constexpr std::size_t kMost = 64;
        Words out{""};
        while (!word.empty()) {
            const auto dollar = std::min(word.find('$'), word.size());
            const auto plain = word.substr(0, dollar);
            if (plain.contains('`')) {
                return std::nullopt;
            }
            for (auto& o : out) {
                o += plain;
            }
            word.remove_prefix(dollar);
            if (word.empty()) {
                break;
            }
            word.remove_prefix(1);
            const bool braced = word.starts_with('{');
            word.remove_prefix(braced ? 1 : 0);
            const auto* const end = std::ranges::find_if_not(word, [](char c) {
                return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
            });
            const std::string name(word.begin(), end);
            word.remove_prefix(name.size());
            if (name.empty() || std::isdigit(static_cast<unsigned char>(name.front())) != 0 ||
                (braced && !word.starts_with('}'))) {
                return std::nullopt; // `$$`, `$1`, `${x:-y}`
            }
            word.remove_prefix(braced ? 1 : 0);
            std::optional<Words> values;
            if (const auto known = variables_.find(name); known != variables_.end()) {
                values = known->second;
            } else if (auto here = place(name, dir_)) {
                values = Words{*std::move(here)};
            } else if (const char* set = std::getenv(name.c_str()); // NOLINT(concurrency-mt-unsafe)
                       set != nullptr) {
                values = Words{set};
            }
            if (!values || values->size() * out.size() > kMost) {
                return std::nullopt;
            }
            Words next;
            for (const auto& o : out) {
                for (const auto& v : *values) {
                    next.push_back(o + v);
                }
            }
            out = std::move(next);
        }
        // Unquoted, the shell would make several words of it, and the quotes are gone here.
        const bool splits = std::ranges::any_of(out, [](const std::string& o) {
            return o.find_first_of(" \t\n") != std::string::npos;
        });
        return splits ? std::nullopt : std::optional(std::move(out));
    }

    // `both`: what follows may run where it was as well.
    void change_dir(const Words& w, bool both, std::vector<std::filesystem::path>& dirs) {
        constexpr std::size_t kMost = 16;
        const auto word = cd_target(w);
        std::vector<std::filesystem::path> next;
        for (const auto& from : dirs) {
            dir_ = from;
            const auto to = word ? spelled_out(*word) : std::nullopt;
            if (!to || to->size() != 1 || !literal_cd({"cd", to->front()})) {
                if (!sure_ || both) {
                    next.push_back(from); // unknown: what follows is checked against where it was
                }
                continue;
            }
            auto dir = cd_path(w, from, to->front());
            std::error_code ec;
            if (both || !std::filesystem::is_directory(dir, ec)) { // one that fails goes nowhere
                next.push_back(from);
            }
            next.push_back(std::move(dir));
        }
        if (next.size() > kMost) { // each may double them: the newest count
            next.erase(next.begin(), next.end() - static_cast<std::ptrdiff_t>(kMost));
        }
        dirs = std::move(next);
    }

    // The git command this is, if any; where `-C` hides its directory, it may be the user's.
    [[nodiscard]] std::optional<GitCall> git_in(Words w) const {
        bool hidden = false;
        for (std::size_t k = 1; k + 1 < w.size() && basename(w.front()) == "git"; ++k) {
            if (w[k] == "-C") {
                const auto to = spelled_out(w[++k]);
                hidden = hidden || !to || to->empty();
                w[k] = hidden ? w[k] : to->front();
            } else if (!w[k].starts_with('-')) {
                break;
            }
        }
        auto g = git_call(w, dir_);
        if (g && hidden) {
            g->dir = work_.root;
        }
        return g;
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
        const auto g = git_in(w);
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
        if (g->sub == "rm" && !has(options(g->args), "--cached") &&
            !flag(g->args, 'n', "--dry-run")) {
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

    static bool has(std::span<const std::string> args, std::string_view option) {
        return std::ranges::any_of(args, [&](std::string_view a) { return is_option(a, option); });
    }

    // Is `a` this option? Git takes a long one cut short (`--workt`), and with `=value`.
    static bool is_option(std::string_view a, std::string_view option) {
        constexpr std::size_t kShortest = 3; // `--h`
        const auto name = a.substr(0, a.find('='));
        return a == option ||
               (option.starts_with("--") && name.size() >= kShortest && option.starts_with(name));
    }

    // Up to the `--` past which every word is a path.
    static std::span<const std::string> options(const Words& args) {
        return std::span(args).first(
            static_cast<std::size_t>(std::ranges::find(args, "--") - args.begin()));
    }

    // `-f` also as one letter of `-fd`, up to a letter that takes the rest as its value (`-sHEAD`).
    static bool flag(const Words& args, char letter, std::string_view name) {
        return std::ranges::any_of(options(args), [&](const std::string_view a) {
            return is_option(a, name) || (a.size() > 1 && a[0] == '-' && a[1] != '-' &&
                                          a.substr(0, a.find_first_of("sebBcC")).contains(letter));
        });
    }

    // The words that are no options; after `--` every one. `with_value`: the options that have one,
    // attached (`-smain`) or as the next word (`-s main`, `-fde '*.txt'`).
    static Words operands(const Words& args, std::span<const std::string_view> with_value = {}) {
        Words out;
        bool all = false;
        const auto takes_next = [&](std::string_view a) {
            if (a.starts_with("--")) {
                return !a.contains('=') && std::ranges::any_of(with_value, [&](std::string_view o) {
                    return is_option(a, o);
                });
            }
            for (std::size_t at = 1; at < a.size(); ++at) {
                if (std::ranges::contains(with_value, std::string{'-', a[at]})) {
                    return at + 1 == a.size(); // else the rest of the word is its value
                }
            }
            return false;
        };
        for (std::size_t k = 0; k < args.size(); ++k) {
            if (!all && args[k] == "--") {
                all = true;
            } else if (all || args[k].size() < 2 || !args[k].starts_with('-')) {
                out.push_back(args[k]);
            } else if (takes_next(args[k])) {
                ++k;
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
        }
        const auto paths = spelled_out(word);
        return !paths ? unseen(what) : first_of(*paths, [&](const std::string& p) {
            auto refused = no_copy_anywhere(what, p);
            return refused ? refused : target(what, p, Glob::shell);
        });
    }

    // What git has no copy of though it is no uncommitted work, the repository itself and an
    // `.env`: the command runs, and a copy is kept.
    Found no_copy_anywhere(std::string_view what, const std::string& word) {
        for (const auto& found : globbed(word, dir_)) {
            const auto path = (dir_ / found).lexically_normal();
            const auto git = work_.root / ".git";
            if (under(git, path) && std::filesystem::is_directory(git, ignored_)) {
                if (under(where_.scratch, path)) { // the copy would go with it
                    return Redirect{std::format(
                        "refused: {} would delete the checkout as a whole: its .git holds every "
                        "commit, branch and stash that was never pushed. Delete what is in it by "
                        "name; lol keeps a copy of a .git that goes.",
                        what)};
                }
                unasked_.emplace_back(".git");
            } else if (is_env_file(path) && under(path, work_.root) && !lols_own(path)) {
                unasked_.push_back(path.lexically_relative(work_.root).string());
            }
        }
        return std::nullopt;
    }

    // The paths a word stands for: its variables, `~` and braces, and of the files a glob finds
    // those that its pattern alone would miss. nullopt: only the shell knows.
    [[nodiscard]] std::optional<Words> spelled_out(const std::string& word) const {
        const auto values =
            word.contains('$') || word.contains('`') ? expanded(word) : std::optional(Words{word});
        if (!values) {
            return std::nullopt;
        }
        Words out;
        for (const auto& value : *values) {
            const auto each = unfolded(value);
            if (!each) {
                return std::nullopt;
            }
            for (const auto& path : *each) {
                if (path.empty()) {
                    continue; // `"$dir"` without `dir` is no path at all
                }
                for (const auto& found : globbed(path, dir_)) {
                    if (found == path || hides(found)) {
                        out.push_back(found);
                    }
                    // `rm $f` without quotes, and those are gone here: a blank in it parts it.
                    if (value != word && found.find_first_of(" \t\n") != found.npos) {
                        std::ranges::move(by_blanks(found), std::back_inserter(out));
                    }
                }
            }
        }
        return out;
    }

    static Words by_blanks(const std::string& text) {
        Words out;
        std::istringstream words(text);
        for (std::string word; words >> word;) {
            out.push_back(word);
        }
        return out;
    }

    // Does this path lead through a link, or into a directory recorded as a whole?
    [[nodiscard]] bool hides(const std::string& path) const {
        namespace fs = std::filesystem;
        const auto at = (dir_ / path).lexically_normal();
        std::error_code ec;
        const auto parent = at.parent_path(); // of `link/` it is `link`
        const auto [known, fresh] = through_.try_emplace(parent.string(), false);
        if (fresh) {
            known->second = fs::weakly_canonical(parent, ec) != parent;
        }
        return known->second || under(at, where_.scratch / kKeptDir) ||
               std::ranges::any_of(work_.files, [&](const UserFile& file) {
                   return file.path.ends_with('/') &&
                          under(at, (work_.root / file.path).parent_path());
               });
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
        if (!where_.scratch.empty() && !spares_kept) {
            // What was moved there is the user's, also in a tree that was clean.
            const UserWork moved{
                .root = std::filesystem::weakly_canonical(where_.scratch, ignored_),
                .files = {{.path = std::format("{}/", kKeptDir), .hash = {}, .untracked = true}},
                .incomplete = {}};
            if (!lost_with(moved, dir_, path, glob).empty()) {
                return only_copies();
            }
        }
        if (!work_.incomplete.empty() && lols_own(dir_ / path)) {
            return std::nullopt;
        }
        return refuse(what, lost_with(work_, dir_, path, glob, untracked_only, most()));
    }

    [[nodiscard]] Redirect only_copies() const {
        return Redirect{std::format(
            "refused: {} holds files of the user's that were moved there instead of deleted; "
            "nothing else has a copy. Delete the rest of the scratch dir by name.",
            (where_.scratch / kKeptDir).string())};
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
        const auto dir = std::exchange(dir_, std::filesystem::weakly_canonical(g.dir, ignored_));
        auto refused = first_of(specs, [&](const std::string& spec) -> Found {
            if (spec == ":/" || spec == ":") {
                return whole_tree(g, what, false);
            }
            const auto each = spec.starts_with(':') ? std::nullopt : spelled_out(spec);
            return !each ? unseen(what) : first_of(*each, [&](const std::string& p) {
                return target(what, p, Glob::pathspec, false, true);
            });
        });
        dir_ = dir;
        return refused;
    }

    // Commands over a whole checkout: another one (a worktree of the run's own) is not the user's.
    Found whole_tree(const GitCall& g, std::string_view what, bool untracked_only) {
        if (other_checkout(g)) {
            return std::nullopt;
        }
        auto lost = lost_with(work_, work_.root, {}, Glob::pathspec, untracked_only, most());
        // One the user had deleted comes back, and what they had staged of it is gone.
        for (const auto& file : work_.files) {
            if (!untracked_only && file.hash == 0 && lost.size() < most() &&
                !std::filesystem::exists(work_.root / file.path, ignored_)) {
                lost.push_back(file.path);
            }
        }
        return refuse(what, std::move(lost));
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
        const auto dir = std::exchange(dir_, std::filesystem::weakly_canonical(g.dir, ignored_));
        Words specs;
        for (const auto& word : operands(g.args, kWithValue)) {
            const auto each = spelled_out(word);
            if (!each) {
                specs.assign(1, "."); // it may be all of it
                break;
            }
            specs.insert(specs.end(), each->begin(), each->end());
        }
        auto refused = clean_paths(g, std::move(specs));
        dir_ = dir;
        return refused;
    }

    Found clean_paths(const GitCall& g, Words specs) {
        const bool ignored = flag(g.args, 'x', "-x") || flag(g.args, 'X', "-X");
        if (specs.empty()) {
            specs.emplace_back(".");
        }
        for (const auto& spec : specs) {
            const auto path = (dir_ / spec).lexically_normal();
            if (ignored && !other_checkout(g) &&
                (spec.starts_with(':') || under(work_.root, path) || holds_env_file(path))) {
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

    static bool is_env_file(const std::filesystem::path& path) {
        const auto name = path.filename().string();
        return name == ".env" || (name.starts_with(".env.") && !name.ends_with("example") &&
                                  !name.ends_with("sample") && !name.ends_with("template"));
    }

    // Is this an `.env` or `.env.local`, or is there one in it? In a directory too big to look
    // through: yes. A pattern stands for all of the directory it begins in.
    [[nodiscard]] bool holds_env_file(const std::filesystem::path& path) const {
        namespace fs = std::filesystem;
        auto dir = path;
        while (dir.native().find_first_of("*?[") != std::string::npos) {
            dir = dir.parent_path();
        }
        std::error_code ec;
        if (is_env_file(dir) && fs::exists(fs::symlink_status(dir, ec))) {
            return true;
        }
        int walked = 0;
        for (fs::recursive_directory_iterator
                 at(dir, fs::directory_options::skip_permission_denied, ec),
             end;
             !ec && at != end;
             at.increment(ec)) {
            if (++walked > kWalked || is_env_file(at->path())) {
                return true;
            }
        }
        return false;
    }

    static bool truncates(const Redir& r) { // `>>` adds, `>&2` is a descriptor
        return (r.op == ">" || r.op == ">|" || r.op == "&>") && !r.target.empty();
    }

    // `echo KEY= > .env`: the file is written as the run means to, but of an `.env` nothing else
    // has what was in it.
    Found env_written_over(const std::vector<Redir>& redirects) {
        for (const auto& r : redirects | std::views::filter(truncates)) {
            for (const auto& path : spelled_out(r.target).value_or(Words{})) {
                if (auto refused = no_copy_anywhere(">", path)) {
                    return refused;
                }
            }
        }
        return std::nullopt;
    }

    Found written_over(std::string_view command,
                       std::string_view what,
                       const std::vector<Redir>& redirects) {
        for (const auto& r : redirects | std::views::filter(truncates)) {
            if (auto refused = shell_target(command, what, r.target)) {
                return refused;
            }
        }
        return std::nullopt;
    }

    // ---- programs that delete what they find ----

    Found find(const Words& args) {
        const FindNames found(args, dir_);
        bool takes = found.deletes();
        for (std::size_t k = 0; k < args.size(); ++k) {
            if (args[k] != "-exec" && args[k] != "-execdir") {
                continue;
            }
            const auto rest = std::span(args).subspan(k + 1);
            const auto end = std::ranges::find_if(
                rest, [](const std::string& a) { return a == ";" || a == "\\;" || a == "+"; });
            const auto run = runs(std::span(rest.begin(), end));
            if (run.hidden) {
                return unseen("find");
            }
            if (!run.takes) {
                continue;
            }
            takes = true;
            const bool git = basename(run.words.front()) == "git";
            for (const auto& start : git ? found.starts() : std::vector<FindNames::Start>{}) {
                std::error_code ec;
                if (std::filesystem::is_symlink(start.top, ec) && found.may_print(start.as)) {
                    // rm takes the link, git goes where it leads.
                    const auto to = std::filesystem::weakly_canonical(start.top, ec);
                    if (auto refused = target("find", to, Glob::pathspec, false, true)) {
                        return refused;
                    }
                }
            }
        }
        return takes ? hits(found) : std::nullopt;
    }

    // Those of `files`, told from `root`, that find prints, or a directory they are in.
    [[nodiscard]] Words
    taken(const FindNames& find, const std::filesystem::path& root, const Words& files) const {
        namespace fs = std::filesystem;
        std::error_code ec;
        const auto top = fs::weakly_canonical(root, ec);
        Words out;
        for (const auto& file : files) {
            if (out.size() == most()) {
                break;
            }
            const auto path = top / file;
            if (fs::symlink_status(file.ends_with('/') ? path.parent_path() : path, ec).type() ==
                fs::file_type::not_found) {
                continue;
            }
            bool lost = find.may_take(path, top);
            if (!lost && file.ends_with('/')) { // a whole directory: what is in it is not listed
                int walked = 0;
                for (fs::recursive_directory_iterator
                         at(path, fs::directory_options::skip_permission_denied, ec),
                     end;
                     !lost && !ec && at != end;
                     at.increment(ec)) {
                    lost = ++walked > kWalked || find.may_take(at->path(), top);
                }
            }
            if (lost) {
                out.push_back(file);
            }
        }
        return out;
    }

    // What find prints, lost.
    Found hits(const FindNames& find) {
        if (!find.known()) {
            return unseen("find");
        }
        if (!where_.scratch.empty() &&
            !taken(find, where_.scratch, {std::format("{}/", kKeptDir)}).empty()) {
            return only_copies();
        }
        if (!work_.incomplete.empty()) {
            for (const auto& start : find.starts()) {
                if (auto refused =
                        target("find", find.follows() ? work_.root : start.top, Glob::pathspec)) {
                    return refused;
                }
            }
            return std::nullopt;
        }
        Words files;
        std::ranges::transform(work_.files, std::back_inserter(files), &UserFile::path);
        return refuse("find", taken(find, work_.root, files));
    }

    // `./calc.py old.orig` is two files to a plain xargs: is one of them the user's? Asked of each
    // name find may print that xargs would take apart, up to kWalked names.
    Found taken_apart(std::string_view what, const FindNames& found, const XargsLine& how) {
        namespace fs = std::filesystem;
        const auto options = fs::directory_options::skip_permission_denied |
                             (found.follows() ? fs::directory_options::follow_directory_symlink
                                              : fs::directory_options::none);
        const auto apart = std::string(how.cuts) + (how.quotes ? "'\"\\" : "");
        const auto check = [&](const std::string& name) {
            return name.find_first_of(apart) == name.npos || !found.may_print(name)
                       ? std::nullopt
                       : first_of(how.words_of(name), [&](const std::string& word) {
                             return target(what, word, Glob::pathspec);
                         });
        };
        int walked = 0;
        for (const auto& start :
             work_.files.empty() ? std::vector<FindNames::Start>{} : found.starts()) {
            if (auto refused = check(start.as)) {
                return refused;
            }
            std::error_code ec;
            if (fs::is_symlink(start.top, ec) && !found.follows()) {
                continue;
            }
            for (fs::recursive_directory_iterator at(start.top, options, ec), end;
                 !ec && at != end && walked < kWalked;
                 at.increment(ec), ++walked) {
                if (at.depth() + 1 >= found.deepest() || at->path().filename() == ".git") {
                    at.disable_recursion_pending();
                }
                const auto below = at->path().native().substr(start.top.native().size());
                if (auto refused =
                        check(start.as + (start.as.ends_with('/') ? below.substr(1) : below))) {
                    return refused;
                }
            }
        }
        return std::nullopt;
    }

    // What `find -exec` or xargs runs.
    struct Runs {
        Words words{};       // from the program on
        bool takes = false;  // it deletes or reverts what it is handed, and nothing else
        bool hidden = false; // it does, but to more or other files than it is handed
    };

    static Runs runs(std::span<const std::string> args) {
        static constexpr std::array<std::string_view, 4> kTakes{
            "checkout", "restore", "clean", "rm"};
        const Words all(args.begin(), args.end());
        Runs out{.words = Words(all.begin() + static_cast<std::ptrdiff_t>(command_index(all)),
                                all.end())};
        if (out.words.empty()) {
            return out;
        }
        const auto name = basename(out.words.front());
        const bool git = name == "git" && std::ranges::any_of(kTakes, [&](std::string_view sub) {
                             return has(out.words, sub);
                         });
        if (git || name == "rm" || name == "unlink" || name == "shred") {
            // Past the program, and git's subcommand, a word that is no option is a file.
            const auto files = operands(out.words) | std::views::drop(git ? 2 : 1);
            out.takes = std::ranges::all_of(files, handed);
            out.hidden = !out.takes;
        } else if (name == "sh" || name == "bash" || name == "dash" || name == "zsh") {
            for (const auto& script : out.words | std::views::drop(1)) { // `-c 'rm "$1"' _ {}`
                for (const auto& w : parse_commands(script).commands) {
                    const auto inner = runs(w);
                    out.takes = out.takes || inner.takes;
                    out.hidden = out.hidden || inner.hidden;
                }
            }
        }
        return out;
    }

    // `{}`, or how a script names what it is handed.
    static bool handed(std::string_view word) {
        static constexpr std::array<std::string_view, 5> kHanded{"{}", "$0", "$1", "$@", "$*"};
        return std::ranges::contains(kHanded, word);
    }

    // The `find` whose output feeds an xargs, straight or through filters that only drop or order
    // lines.
    struct Fed {
        const Words* find = nullptr; // null for anything else
        bool by_lines = false;       // a filter cuts at each newline, also one in a name
    };

    static Fed fed_by(const Parsed& parsed, std::size_t at) {
        Fed out;
        while (at > 0 && parsed.pipes(at - 1)) {
            const auto& w = parsed.commands[--at];
            const auto i = command_index(w);
            if (i < w.size() && basename(w[i]) == "find" &&
                !std::ranges::contains(parsed.expands[at], true)) {
                out.find = &w;
                return out;
            }
            if (i >= w.size() || !passes_lines(w, i)) {
                return {};
            }
            out.by_lines = out.by_lines || !flag(w, 'z', "--zero-terminated");
        }
        return {};
    }

    Found xargs(const Words& args, const Fed& fed) {
        XargsLine how(args);
        const auto run = runs(std::span(args).subspan(how.program));
        if (!run.takes && !run.hidden) {
            return std::nullopt;
        }
        const auto what = "xargs " + run.words.front();
        // `find … | xargs rm -f`: what find prints is known, as long as rm gets it as it is.
        const auto name = basename(run.words.front());
        const bool as_is =
            fed.find != nullptr && how.known &&
            (name == "rm" || name == "unlink" || name == "shred") &&
            std::ranges::all_of(run.words | std::views::drop(1), [&how](const std::string& a) {
                return a.starts_with('-') || a == how.marker;
            });
        if (!as_is) {
            return unseen(what);
        }
        if (fed.by_lines && how.cuts.empty()) {
            how.cuts = "\n";
        }
        const auto i = command_index(*fed.find);
        const FindNames found{std::span{*fed.find}.subspan(i + 1), dir_};
        if (!found.prints_paths()) {
            return unseen(what);
        }
        if (auto refused = hits(found); refused || how.cuts.empty()) {
            return refused;
        }
        return taken_apart(what, found, how);
    }

    // ---- answers ----

    // Losses the user's words allow are listed whole, to be copied; else three name the refusal.
    [[nodiscard]] std::size_t most() const {
        return work_.asked.empty() ? 3 : std::numeric_limits<std::size_t>::max();
    }

    Found unseen(std::string_view what) {
        if (sure_) {
            return std::nullopt;
        }
        if (const auto kept = where_.scratch / kKeptDir;
            !where_.scratch.empty() && std::filesystem::is_directory(kept, ignored_) &&
            !std::filesystem::is_empty(kept, ignored_)) {
            return Redirect{std::format(
                "refused: lol cannot see which files this {} would hit, and {} holds the only copy "
                "of files of the user's. Name the files literally, only ones this run made.",
                what,
                kept.string())};
        }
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
    [[nodiscard]] Allow allow() && {
        const auto once = [](std::vector<std::string>& files) {
            std::ranges::sort(files);
            const auto [first, last] = std::ranges::unique(files);
            files.erase(first, last);
        };
        once(keep_);
        std::erase_if(unasked_, [this](const auto& f) { return std::ranges::contains(keep_, f); });
        once(unasked_);
        return {.keep = std::move(keep_), .unasked = std::move(unasked_)};
    }

private:
    const Where& where_;
    const UserWork& work_;
    bool sure_;
    std::filesystem::path dir_;
    // The names a walk looks at before it gives up.
    static constexpr int kWalked = 50'000;
    // Directories asked about by hides(): is there a link on the way?
    mutable std::map<std::string, bool, std::less<>> through_;
    std::error_code ignored_;
    std::vector<std::string> keep_;    // losses as asked: copied to kept/ before the command runs
    std::vector<std::string> unasked_; // Allow::unasked
    Variables variables_;              // of the line being read
};

} // namespace

Verdict keeps_user_work(std::string_view command,
                        const Parsed& parsed,
                        const Where& where,
                        const UserWork& work) {
    Keeper keeper(where, work);
    if (auto refused = keeper.check(command, parsed, where.cwd, 0)) {
        return *refused;
    }
    auto allow = std::move(keeper).allow();
    // Once more with the places it asks for (`$(git rev-parse --git-dir)`) known, for what git has
    // no copy of. That can only add a copy, or refuse the checkout as a whole: it lets nothing go.
    const auto named = places_named(command);
    if (named == command && !command.contains("PWD")) {
        return allow;
    }
    const UserWork no_files{.root = work.root};
    Keeper again(where, no_files, true);
    if (auto refused = again.check(named, parse_commands(named), where.cwd, 0)) {
        return *refused;
    }
    for (auto& file : std::move(again).allow().unasked) {
        if (!std::ranges::contains(allow.keep, file) &&
            !std::ranges::contains(allow.unasked, file)) {
            allow.unasked.push_back(std::move(file));
        }
    }
    std::ranges::sort(allow.unasked);
    return allow;
}

namespace {

// Copies what is at `from` to `to`; into a name that is taken, `to` with the first free `.N`.
// False: there is nothing.
bool copy_aside(const std::filesystem::path& from, std::filesystem::path to, std::error_code& ec) {
    namespace fs = std::filesystem;
    // Is anything at `p`? An entry that cannot be looked up (a directory not searchable) is an
    // error, never a free name: asked again and again, it would loop for ever.
    const auto there = [&ec](const fs::path& p) {
        const auto type = fs::symlink_status(p, ec).type();
        if (type == fs::file_type::not_found) {
            ec.clear();
            return false;
        }
        return !ec;
    };
    if (!there(from)) {
        return false;
    }
    if (to.filename().empty()) {
        to = to.parent_path(); // `data/`, a directory of the user's
    }
    const auto base = to;
    for (int n = 1; !ec && there(to); ++n) {
        to = base;
        to += std::format(".{}", n);
    }
    if (!ec) {
        fs::create_directories(to.parent_path(), ec);
    }
    if (ec) {
        return false;
    }
    constexpr auto kWhole = fs::copy_options::recursive | fs::copy_options::copy_symlinks;
    if (from.filename() == ".git") {
        // It may be gigabytes. Git writes a file anew and renames it, so a second name of the old
        // one is a copy.
        fs::copy(from, to, kWhole | fs::copy_options::create_hard_links, ec);
        if (!ec) {
            return true;
        }
        ec.clear(); // another file system
    }
    fs::copy(from, to, kWhole | fs::copy_options::skip_existing, ec);
    return !ec;
}

} // namespace

std::expected<std::string, std::string> keep_copies(const Allow& allow, const Where& where) {
    if ((allow.keep.empty() && allow.unasked.empty()) || where.user_work == nullptr) {
        return std::string();
    }
    if (where.scratch.empty()) {
        return std::unexpected(std::string(
            "not run: the user's files this command loses must be copied to the scratch dir "
            "first, and there is none here. Move them out of the way by name instead."));
    }
    const auto kept = where.scratch / kKeptDir;
    std::string note;
    for (const auto* files : {&allow.keep, &allow.unasked}) {
        std::string copied;
        for (const auto& file : *files) {
            const auto path = std::filesystem::path(file).relative_path();
            // Under its own name git would take kept/ for a repository in this one. And the line
            // that hides the scratch dir from git goes with a `.git`: say it there.
            const bool repository = path == ".git";
            const auto as = repository ? std::filesystem::path("repository.git") : path;
            std::error_code ec;
            if (copy_aside(where.user_work->root / path, (kept / as).lexically_normal(), ec)) {
                if (repository && !(std::ofstream(where.scratch / ".gitignore") << "*\n")) {
                    return std::unexpected(std::format("not run: {} could not be written, and "
                                                       "without it a new repository takes in the "
                                                       "scratch dir.",
                                                       (where.scratch / ".gitignore").string()));
                }
                copied += (copied.empty() ? "" : ", ") + file;
                copied += repository ? " (as repository.git)" : "";
            } else if (ec) {
                return std::unexpected(std::format(
                    "not run: the user's {} could not be copied to {} first ({}). Move it out of "
                    "the way by name instead.",
                    file,
                    kept.string(),
                    ec.message()));
            }
        }
        if (!copied.empty()) {
            note += std::format("{}kept a copy of {}{} in {}/ first, {}; say so in the report",
                                note.empty() ? "" : "; ",
                                files == &allow.keep ? "the user's " : "",
                                copied,
                                kept.string(),
                                files == &allow.keep ? "as their words asked for this loss"
                                                     : "as git has none");
        }
    }
    return note;
}

} // namespace lol::guards
