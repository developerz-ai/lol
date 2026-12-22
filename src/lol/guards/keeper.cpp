#include "lol/guards/keeper.hpp"

#include "lol/guards/git.hpp"
#include "lol/guards/shell.hpp"
#include "lol/tools/walk.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

// One command line, checked against what was uncommitted when the request started. Where it cannot
// tell what a command would hit, it refuses: asking again by name costs a call, the other mistake
// costs the user's work.
class Keeper {
public:
    Keeper(const Where& where, const UserWork& work) : where_(where), work_(work) {}

    [[nodiscard]] std::optional<Redirect>
    check(std::string_view command, const std::filesystem::path& cwd, int depth) {
        const auto parsed = parse_commands(command);
        const auto outer = std::exchange(variables_, variables_of(parsed));
        auto refused = check_all(command, parsed, cwd, depth);
        variables_ = outer;
        return refused;
    }

private:
    using Found = std::optional<Redirect>;
    // What a variable may hold; nullopt: something only the shell knows.
    using Variables = std::map<std::string, std::optional<Words>, std::less<>>;

    Found check_all(std::string_view command,
                    const Parsed& parsed,
                    const std::filesystem::path& cwd,
                    int depth) {
        std::vector<std::filesystem::path> dirs{cwd}; // where the next command may run
        for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
            const auto& w = parsed.commands[at];
            const auto i = command_index(w);
            if (i >= w.size()) {
                continue;
            }
            const auto name = basename(w[i]);
            if (name == "cd" || name == "pushd") {
                change_dir(parsed, w, i, dirs);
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
                if (name == "xargs") {
                    if (auto refused = xargs(args, found_by(parsed, at))) {
                        return refused;
                    }
                } else if (auto refused = one(command, name, w, args, spliced)) {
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

    // The variables the line sets itself: `f=out.txt`, `for f in a b`. Set twice: any of them.
    static Variables variables_of(const Parsed& parsed) {
        Variables out;
        const auto set = [&out](std::string name, std::optional<Words> values) {
            const auto [at, fresh] = out.try_emplace(std::move(name), values);
            if (fresh) {
                return;
            }
            if (!at->second || !values) {
                at->second.reset();
            } else {
                at->second->insert(at->second->end(), values->begin(), values->end());
            }
        };
        for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
            const auto& w = parsed.commands[at];
            const auto& expands = parsed.expands[at];
            const auto i = command_index(w);
            const bool sets = i < w.size() && (w[i] == "export" || w[i] == "readonly" ||
                                               w[i] == "local" || w[i] == "declare");
            for (std::size_t k = 0; k < (sets ? w.size() : i); ++k) {
                if (const auto eq = w[k].find('='); is_assignment(w[k])) {
                    set(w[k].substr(0, eq),
                        expands[k] ? std::nullopt : std::optional(Words{w[k].substr(eq + 1)}));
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
            } else if (name == "PWD") {
                values = Words{dir_.string()};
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

    static void change_dir(const Parsed& parsed,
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
        if (!parsed.nested && std::filesystem::is_directory(dir, ec)) {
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
        return std::ranges::contains(args, option);
    }

    // Up to the `--` past which every word is a path.
    static std::span<const std::string> options(const Words& args) {
        return std::span(args).first(
            static_cast<std::size_t>(std::ranges::find(args, "--") - args.begin()));
    }

    // `-f` also as one letter of `-fd`, up to a letter that takes the rest as its value (`-sHEAD`).
    static bool flag(const Words& args, char letter, std::string_view name) {
        return std::ranges::any_of(options(args), [&](const std::string_view a) {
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
            const auto paths = expanded(word);
            if (!paths) {
                return unseen(what);
            }
            return first_of(*paths, [&](const std::string& p) {
                // `"$dir/x"` without `dir`: only an empty word is no path at all.
                return p.empty() ? std::nullopt : target(what, p, Glob::shell);
            });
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
            // -delete takes a directory only when it is empty.
            const auto type = std::ranges::find(args, "-type");
            const bool directories = type != args.end() && type + 1 != args.end() &&
                                     *(type + 1) == "d" && !has(args, "-o") && !has(args, "-or") &&
                                     !has(args, "!") && !has(args, "-not");
            if (has(args, "-delete") && !directories) {
                return true;
            }
            for (std::size_t k = 0; k + 1 < args.size(); ++k) {
                if ((args[k] == "-exec" || args[k] == "-execdir") && deleter(args, k + 1)) {
                    return true;
                }
            }
            return false;
        };
        return deletes() ? hits(args) : std::nullopt;
    }

    // Where `find <args>` starts.
    static Words starts_of(const Words& args) {
        Words from;
        for (const auto& a : args) {
            if (a.starts_with('-') || a == "(" || a == "!") {
                break;
            }
            from.push_back(a);
        }
        return from.empty() ? Words{"."} : from;
    }

    // The names each alternative (`-o`, `,`) of `find <args>` asks for; one that names none may be
    // anything. Their brackets are not read: that can only take in more.
    static std::vector<Words> names_in(const Words& args) {
        std::vector<Words> names(1);
        for (std::size_t k = 0; k < args.size(); ++k) {
            if (args[k] == "-o" || args[k] == "-or" || args[k] == ",") {
                names.emplace_back();
            } else if (k + 1 < args.size() &&
                       (args[k] == "-name" || args[k] == "-iname" || args[k] == "-path" ||
                        args[k] == "-ipath" || args[k] == "-wholename")) {
                names.back().push_back(args[k + 1]);
            }
        }
        if (has(args, "!") || has(args, "-not")) {
            names.assign(1, {}); // what the names leave out
        }
        return names;
    }

    // Does `find <start>` print the file for this name? From a whole path it prints whole paths. A
    // name that cannot be told from the root (through a link, with `..`) may be any file.
    [[nodiscard]] bool
    printed_for(const std::string& name, const UserFile& file, std::string_view start) const {
        if (name.contains("..")) {
            return true;
        }
        if (named_by(file, name)) {
            return true;
        }
        if (start.find_first_of("/~") != 0 || !name.contains('/')) {
            return false;
        }
        return (name.starts_with('/') && !name.starts_with(work_.root.string() + "/")) ||
               named_by({.path = (work_.root.relative_path() / file.path).string()}, name);
    }

    // The arguments a plain xargs makes of a line: cut at blanks, quotes and backslashes taken off.
    static Words handed_over(std::string_view line) {
        Words out;
        std::string word;
        bool in_word = false;
        char quote = '\0';
        for (std::size_t k = 0; k <= line.size(); ++k) {
            const char c = k < line.size() ? line[k] : '\n';
            if (quote != '\0' ? c == quote : c == '\'' || c == '"') {
                quote = quote == '\0' ? c : '\0';
                in_word = true;
            } else if (quote == '\0' && (c == ' ' || c == '\t' || c == '\n')) {
                if (std::exchange(in_word, false)) {
                    out.push_back(std::exchange(word, {}));
                }
            } else {
                k += quote == '\0' && c == '\\' && k + 1 < line.size() ? 1U : 0U;
                word += k < line.size() ? line[k] : c;
                in_word = true;
            }
        }
        return out;
    }

    // `./calc.py old.orig` is two files to a plain xargs: is one of them the user's? Asked of every
    // name below where `find <args>` starts that xargs would take apart, up to kWalked names;
    // which of them find prints is not worked out.
    Found taken_apart(std::string_view what, const Words& args) {
        constexpr int kWalked = 50'000;
        namespace fs = std::filesystem;
        int deep = std::numeric_limits<int>::max();
        if (const auto at = std::ranges::find(args, "-maxdepth"); args.end() - at > 1) {
            const auto& most = *(at + 1);
            (void)std::from_chars(most.data(), most.data() + most.size(), deep);
        }
        int walked = 0;
        for (const auto& start : work_.files.empty() ? Words{} : starts_of(args)) {
            std::error_code ec;
            const auto top = dir_ / start;
            for (fs::recursive_directory_iterator
                     at(top, fs::directory_options::skip_permission_denied, ec),
                 end;
                 !ec && at != end && walked < kWalked;
                 at.increment(ec), ++walked) {
                if (at.depth() + 1 >= deep || at->path().filename() == ".git") {
                    at.disable_recursion_pending();
                }
                const auto name = at->path().native().substr(top.native().size());
                if (name.find_first_of(" \t\n'\"\\") == std::string::npos) {
                    continue;
                }
                for (const auto& word : handed_over(start + name)) {
                    if (auto refused = target(what, word, Glob::pathspec)) {
                        return refused;
                    }
                }
            }
        }
        return std::nullopt;
    }

    // What `find <args>` prints, lost.
    Found hits(const Words& args) {
        const auto from = starts_of(args);
        const auto names = names_in(args);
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
                work_.files, std::back_inserter(found.files), [&](const UserFile& file) {
                    return std::ranges::any_of(names, [&](const Words& all) {
                        return std::ranges::all_of(
                            all, [&](const auto& name) { return printed_for(name, file, start); });
                    });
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

    // The arguments of the `find` whose output feeds command `at`, straight or through a filter
    // that only drops or orders lines; null for anything else.
    static const Words* found_by(const Parsed& parsed, std::size_t at) {
        static constexpr std::array<std::string_view, 5> kFilters{
            "grep", "sort", "head", "tail", "uniq"};
        while (at > 0 && parsed.pipes(at - 1)) {
            const auto& w = parsed.commands[--at];
            const auto i = command_index(w);
            if (i < w.size() && basename(w[i]) == "find" &&
                !std::ranges::contains(parsed.expands[at], true)) {
                return &w;
            }
            if (i >= w.size() || !std::ranges::contains(kFilters, basename(w[i]))) {
                return nullptr;
            }
        }
        return nullptr;
    }

    // Where the program of an `xargs` line stands: past the options and their values.
    static std::size_t xargs_program(const Words& args) {
        static constexpr std::array<std::string_view, 6> kWithValue{"--arg-file",
                                                                    "--delimiter",
                                                                    "--max-args",
                                                                    "--max-chars",
                                                                    "--max-procs",
                                                                    "--process-slot-var"};
        std::size_t k = 0;
        while (k < args.size() && args[k].size() > 1 && args[k].starts_with('-')) {
            const std::string_view a = args[k++];
            if (a == "--") {
                break;
            }
            // `-n 1`, `-0n 1`; `-n1` holds its own.
            const auto value = a.starts_with("--") ? a.npos : a.find_first_of("adEILnPs", 1);
            k += std::ranges::contains(kWithValue, a) || value == a.size() - 1 ? 1U : 0U;
        }
        return k;
    }

    Found xargs(const Words& args, const Words* find_line) {
        const auto k = xargs_program(args);
        if (k >= args.size() || !deleter(args, k)) {
            return std::nullopt;
        }
        const Words how(args.begin(), args.begin() + static_cast<std::ptrdiff_t>(k));
        const bool from_file =
            flag(how, 'a', "--arg-file") || std::ranges::any_of(how, [](const std::string& a) {
                return a.starts_with("--arg-file=");
            });
        // Handed over by the word, `draft notes.txt` is two files.
        const bool whole = flag(how, '0', "--null") || flag(how, 'd', "--delimiter") ||
                           flag(how, 'I', "--replace") || flag(how, 'i', "--replace");
        // `find … | xargs rm -f`: what find prints is known, as long as rm gets it as it is.
        const auto own = std::span(args).subspan(k + 1);
        const bool as_is =
            find_line != nullptr && !from_file && basename(args[k]) != "git" &&
            (whole || std::ranges::none_of(*find_line,
                                           [](const std::string& a) {
                                               return a.find_first_of(" \t\n") != a.npos;
                                           })) &&
            std::ranges::all_of(own, [&how](const std::string& a) {
                return a.starts_with('-') || a == "{}" || has(how, a);
            });
        if (!as_is) {
            return unseen("xargs " + args[k]);
        }
        const auto i = command_index(*find_line);
        const Words found(find_line->begin() + static_cast<std::ptrdiff_t>(i) + 1,
                          find_line->end());
        if (auto refused = hits(found); refused || whole) {
            return refused;
        }
        return taken_apart("xargs " + args[k], found);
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
    Variables variables_;           // of the line being read
};

} // namespace

Verdict keeps_user_work(std::string_view command, const Where& where, const UserWork& work) {
    Keeper keeper(where, work);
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

} // namespace lol::guards
