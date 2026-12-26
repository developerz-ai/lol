#include "lol/guards/keeper.hpp"

#include "lol/guards/by_name.hpp"
#include "lol/guards/expand.hpp"
#include "lol/guards/find_names.hpp"
#include "lol/guards/git.hpp"
#include "lol/guards/shell.hpp"
#include "lol/guards/variables.hpp"
#include "lol/guards/xargs_line.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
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
#include <set>
#include <span>
#include <sstream>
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
    // `sure`: a second look at a line that may run. Nothing in it is a guess: a word that only the
    // shell knows, and what stands behind a `cd` to one, are passed over.
    Keeper(const Where& where, const UserWork& work, bool sure = false)
        : where_(where), work_(work), sure_(sure) {}

    [[nodiscard]] std::optional<Redirect>
    check(const Parsed& parsed, const std::filesystem::path& cwd, int depth) {
        const auto outer = std::exchange(variables_, {});
        auto refused = check_inside(parsed, cwd, depth);
        variables_ = outer;
        return refused;
    }

    [[nodiscard]] std::size_t looks() const { return looks_.taken(); }

private:
    using Found = std::optional<Redirect>;

    static constexpr int kDeepest = 3; // shells and substitutions in one another

    // A `"$(…)"` of the line that is being read: a subshell, which knows the line's variables.
    Found check_inside(const Parsed& parsed, const std::filesystem::path& cwd, int depth) {
        const auto outer = variables_;
        variables_.learn(parsed, cwd);
        look(parsed.commands.size() + variables_.size() / 8);
        runners_.learn(parsed);
        auto refused = check_all(parsed, cwd, depth);
        variables_ = outer;
        return refused;
    }

    // Reads on as long as anybody can follow the line; from then on what deletes is refused unread.
    void look(std::size_t looks) const { lost_ = !looks_.take(looks) || lost_; }

    // A line in a shell or a substitution of its own; empty past the deepest.
    [[nodiscard]] Parsed read(const std::string& line, int depth) const {
        look(line.size() / 256);
        return parse_commands(depth < kDeepest && !lost_ ? line : std::string());
    }

    Found check_all(const Parsed& parsed, const std::filesystem::path& cwd, int depth) {
        std::vector<Stand> dirs{{.dir = cwd}};  // where the next command may run
        std::vector<Stand> stayed;              // and where, had a `cd` been skipped
        std::vector<Stand> left;                // where it stood before: `cd -`
        std::vector<std::vector<Stand>> pushed; // and before each `pushd`
        std::vector<Loop> loops;
        Blocks<Stand> blocks;
        for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
            if (at > 0 && parsed.links[at - 1] != Link::and_then) {
                dirs.insert(dirs.end(), stayed.begin(), stayed.end());
                stayed.clear();
            }
            blocks.enter(parsed, at, dirs, stayed);
            keep(dirs);
            if (runs_again(parsed.commands[at], at, dirs, blocks, loops)) {
                at = loops.back().at;
                continue;
            }
            // First what the line means to do, then what it does when a `cd` fails.
            std::ranges::stable_partition(dirs, std::logical_not{}, &Stand::fell);
            look(1);
            if (lost_) {
                if (may_take(parsed, at)) {
                    return too_long();
                }
                continue;
            }
            const auto inside = read(parsed.inside[at], depth);
            const bool writes = std::ranges::any_of(parsed.redirects[at], truncates);
            for (const auto& stand : dirs) {
                if (inside.commands.empty() && !writes) {
                    break; // the same from everywhere: nothing
                }
                look(1);
                stand_in(stand, blocks.in_function());
                if (const auto here = dir_; !inside.commands.empty()) {
                    if (auto refused = check_inside(inside, here, depth + 1)) {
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
            if (name == "cd" || name == "pushd" || name == "popd") {
                look(dirs.size());
                if (cd_may_not_last(parsed, at)) {
                    add_fallen(stayed, dirs);
                }
                const auto from = dirs;
                if (name == "popd" || turns_stack(w)) {
                    take_back(w, cd_may_be_left_out(parsed, at), dirs, pushed);
                    keep(stayed);
                    continue;
                }
                if (name == "pushd") {
                    pushed.push_back(from);
                }
                auto failed = change_dir(w, cd_may_be_left_out(parsed, at), dirs, left);
                left.insert(left.end(), from.begin(), from.end());
                keep(left);
                const bool inverted = std::ranges::contains(std::span(line).first(i), "!");
                auto& then = parsed.links[at] == Link::and_then && !inverted ? stayed : dirs;
                std::ranges::move(failed, std::back_inserter(then));
                keep(stayed);
                continue;
            }
            const auto called = inner_line(parsed, at, i);
            const auto inner = read(called, depth);
            for (const auto& stand : dirs) {
                if (inner.commands.empty() && !runners_.calls(w) && !may_lose(w)) {
                    break;
                }
                look(1);
                stand_in(stand, blocks.in_function());
                if (auto refused =
                        command(parsed, at, w, called, inner, blocks.in_function(), depth)) {
                    return refused;
                }
            }
            if (name == "eval") { // which may hold a `cd`
                std::ranges::for_each(dirs, [](Stand& stand) { stand.guess = true; });
            }
        }
        return std::nullopt;
    }

    // Command `at`, `w` from its program on, where the shell stands now. `inner`: `called` read,
    // the line it has a shell run.
    Found command(const Parsed& parsed,
                  std::size_t at,
                  const Words& w,
                  const std::string& called,
                  const Parsed& inner,
                  bool in_function,
                  int depth) {
        const auto here = stand_;
        if (!inner.commands.empty()) {
            if (auto refused = check(inner, dir_, depth + 1)) {
                return refused;
            }
            stand_in(here, in_function);
        }
        if (depth < kDeepest) {
            auto anew = by_name(
                w, called, in_function, [this](std::string_view word) { return filled(word); });
            std::ranges::move(runners_.called(w), std::back_inserter(anew.lines));
            for (const auto& line : anew.lines) {
                if (auto refused = check_inside(read(line, depth), dir_, depth + 1)) {
                    return refused;
                }
                stand_in(here, in_function);
            }
            if (anew.unseen) {
                return unseen("command");
            }
        }
        const auto name = basename(w.front());
        const Words args(w.begin() + 1, w.end());
        const bool spliced = parsed.cut[at];
        if (auto refused = name == "xargs"             ? xargs(args, fed_by(parsed, at))
                           : spliced && name == "find" ? cut_find(parsed, at)
                                                       : one(name, w, args, spliced)) {
            return refused;
        }
        // `git show HEAD:x > x` puts back what was committed: a revert by another name. Any other
        // `>` writes the file as the run means to, like the write tool.
        const auto g = git_in(w);
        return g && (g->sub == "show" || g->sub == "cat-file")
                   ? written_over("git " + g->sub + " >", parsed.redirects[at])
                   : std::nullopt;
    }

    // Is `w`, from its program on, one that a loss may come from, wherever it runs?
    static bool may_lose(const Words& w) {
        static constexpr std::array<std::string_view, 7> kPrograms{
            "rm", "unlink", "shred", "find", "xargs", "git", "eval"};
        return holds_variable(w.front()) || std::ranges::contains(kPrograms, basename(w.front()));
    }

    // Might command `at` take a file away? By its words alone, also those of a shell it starts.
    static bool may_take(const Parsed& parsed, std::size_t at) {
        static constexpr std::array<std::string_view, 5> kDeletes{
            "rm", "unlink", "shred", "-delete", "eval"};
        static constexpr std::array<std::string_view, 7> kReverts{
            "checkout", "restore", "reset", "clean", "switch", "read-tree", "checkout-index"};
        auto text = parsed.inside[at];
        for (const auto& word : parsed.commands[at]) {
            text += word + " ";
        }
        std::ranges::replace_if(
            text, [](char c) { return std::string_view("\n;&|()\"'`/").contains(c); }, ' ');
        const auto words = by_blanks(text);
        const auto names = [&words](const auto& some) {
            return std::ranges::any_of(
                words, [&some](const auto& word) { return std::ranges::contains(some, word); });
        };
        return names(kDeletes) || (std::ranges::contains(words, "git") && names(kReverts));
    }

    // Where the shell stands. `guess`: behind a `cd` to where only the shell knows, it is where it
    // was before.
    struct Stand {
        std::filesystem::path dir;
        bool guess = false;
        bool fell = false; // only when a `cd` before failed or was skipped

        bool operator==(const Stand& other) const {
            return dir.native() == other.dir.native() && guess == other.guess;
        }
    };

    // A loop that stands open: where its first command is, where it started and how the blocks
    // were.
    struct Loop {
        std::size_t at = 0;
        std::vector<Stand> from{};
        Blocks<Stand> blocks{};
        std::vector<Stand> after{}; // where its first round led, while it is read again
    };

    // Is command `at` the `done` of a loop to read once more, from where its first round led? In
    // `for d in x src; do cd $d; …; cd ..; done` the second one starts higher when the first `cd`
    // failed.
    bool runs_again(const Words& line,
                    std::size_t at,
                    std::vector<Stand>& dirs,
                    Blocks<Stand>& blocks,
                    std::vector<Loop>& loops) {
        const auto i = command_index(line);
        const auto before = std::span(line).first(i);
        const std::string_view name = i < line.size() ? std::string_view(line[i]) : "";
        if (name == "for" || name == "select" || std::ranges::contains(before, "while") ||
            std::ranges::contains(before, "until")) {
            loops.push_back({.at = at, .from = dirs, .blocks = blocks});
        } else if (name == "done" && !loops.empty()) {
            auto& loop = loops.back();
            if (loop.after.empty()) {
                auto next = dirs;
                std::erase_if(next, [&](const Stand& stand) {
                    return std::ranges::contains(loop.from, stand);
                });
                if (!next.empty()) {
                    loop.after = std::exchange(dirs, std::move(next));
                    blocks = loop.blocks;
                    again_ = true;
                    return true;
                }
            }
            dirs.insert(dirs.end(), loop.after.begin(), loop.after.end());
            keep(dirs);
            loops.pop_back();
            again_ = std::ranges::any_of(loops, [](const Loop& l) { return !l.after.empty(); });
        }
        return false;
    }

    // A directory that is not there, by no name of its own.
    static constexpr std::string_view kGone = "LOL_GONE";
    static constexpr int kGoneDeepest = 3; // so many levels of them, or more

    // `dir`, or how far it lies below the nearest directory that is there. Where a `cd` went wrong,
    // the next ones lead to `src/src`, `pkg/a/pkg/b` and so on: names without end for nothing.
    [[nodiscard]] std::filesystem::path without_name(const std::filesystem::path& dir) const {
        std::error_code ec;
        auto there = dir;
        int below = 0;
        while (there.has_relative_path() && there != kNewPlace &&
               !std::ranges::contains(made_, there) && !std::filesystem::exists(there, ec)) {
            there = there.parent_path();
            ++below;
        }
        for (int level = 0; level < std::min(below, kGoneDeepest); ++level) {
            there /= kGone;
        }
        return there;
    }

    void add_fallen(std::vector<Stand>& to, const std::vector<Stand>& from) const {
        for (const auto& stand : from) {
            to.push_back({.dir = without_name(stand.dir), .guess = stand.guess, .fell = true});
        }
    }

    // `pushd`, `pushd +1`: one of the places before takes the turn of this one.
    static bool turns_stack(const Words& w) {
        return w.front() == "pushd" &&
               (w.size() == 1 || w[1].starts_with('+') || w[1].starts_with('-'));
    }

    // `popd`: back to before the last `pushd`. Where one failed, it leads to before another one.
    void take_back(const Words& w,
                   bool both,
                   std::vector<Stand>& dirs,
                   std::vector<std::vector<Stand>>& pushed) const {
        if (pushed.empty()) {
            return;
        }
        std::vector<Stand> next;
        for (const auto& before : pushed) {
            add_fallen(next, before);
        }
        if (w.size() > 1 || w.front() == "pushd") {
            next.insert(next.end(), dirs.begin(), dirs.end());
        } else {
            if (both) {
                add_fallen(next, dirs);
            }
            next.insert(next.end(), pushed.back().begin(), pushed.back().end());
            pushed.pop_back();
        }
        dirs = std::move(next);
        keep(dirs);
    }

    // Each place once; where both a `cd` that fails and one that does not lead there, the latter.
    void keep(std::vector<Stand>& places) const {
        std::ranges::stable_partition(places, &Stand::fell);
        lost_ = !keep_few(places) || lost_;
    }

    void stand_in(const Stand& stand, bool in_function) {
        stand_ = stand;
        dir_ = kernel_dir(stand.dir);
        guess_ = stand.guess || in_function;
    }

    // The shell remembers the links it came through, the kernel does not.
    const std::filesystem::path& kernel_dir(const std::filesystem::path& dir) {
        const auto [at, first] = kernel_dirs_.try_emplace(dir.native());
        if (first) {
            at->second = std::filesystem::weakly_canonical(dir, ignored_);
        }
        return at->second;
    }

    [[nodiscard]] Variables::Filled filled(std::string_view word) const {
        return guess_ && names_place(word) ? Variables::Filled{.values = {""}, .cut = true}
                                           : variables_.filled(word, dir_);
    }

    // `word` with each variable in it replaced by what it holds. nullopt: only the shell knows.
    [[nodiscard]] std::optional<Words> expanded(std::string_view word) const {
        auto out = filled(word);
        // Unquoted, the shell would make several words of it, and the quotes are gone here.
        const bool splits = std::ranges::any_of(out.values, has_blank);
        return out.cut || splits ? std::nullopt : std::optional(std::move(out.values));
    }

    static bool has_blank(std::string_view text) {
        return text.find_first_of(" \t\n") != std::string_view::npos;
    }

    // The directories that the word of a `cd` may lead to from here: also those that a glob finds
    // (`for d in */; do cd "$d"`). nullopt: only the shell knows.
    [[nodiscard]] std::optional<Words> cd_words(const std::string& word) const {
        const auto to = spelled_out(word);
        if (!to || to->empty()) {
            return std::nullopt;
        }
        Words out;
        std::error_code ec;
        for (const auto& each : *to) {
            if (each.find_first_of("*?[") == std::string::npos) {
                if (!literal_cd({"cd", each})) {
                    return std::nullopt;
                }
                out.push_back(each);
                continue;
            }
            // The list of a loop is made where its first round starts, not where the next ones do.
            const bool listed = word.contains('$');
            const auto found = listed && again_ ? Words{each} : globbed(each, dir_);
            bool fails = found.size() == 1 || (!listed && found.size() > 2); // to none, to two
            for (const auto& one : found | std::views::drop(1)) {
                if (std::filesystem::is_directory(dir_ / one, ec)) {
                    out.push_back(one);
                } else {
                    fails = true;
                }
            }
            if (fails) {
                out.push_back(each);
            }
        }
        return out;
    }

    static bool deepest(const std::filesystem::path& dir) {
        auto at = dir;
        int levels = 0;
        for (; at.filename() == kGone; at = at.parent_path()) {
            ++levels;
        }
        return levels >= kGoneDeepest;
    }

    // `both`: what follows may run where it was as well. Returns where the shell stands when the
    // `cd` fails, which is no place for what `&&` joins to it.
    std::vector<Stand> change_dir(const Words& w,
                                  bool both,
                                  std::vector<Stand>& dirs,
                                  const std::vector<Stand>& left) {
        const auto word = cd_target(w);
        std::vector<Stand> next;
        std::vector<Stand> failed;
        if (word == "-" && !left.empty()) {
            next = left;
        }
        for (const auto& from : dirs) {
            stand_in(from, false);
            if (both) {
                add_fallen(next, {from});
            }
            if (word == "-" && !left.empty()) {
                continue;
            }
            const auto to = word ? cd_words(*word) : std::nullopt;
            if (!to) {
                if (!sure_) { // what follows is checked against where it was
                    next.push_back({.dir = from.dir, .guess = true, .fell = from.fell});
                }
                continue;
            }
            look(to->size());
            for (const auto& each : *to) {
                auto dir = cd_path(w, from.dir, each);
                // `cd gone/..` fails, though `dir` is there. Out of a directory that is not there
                // yet, which the line made then, the way up is open.
                const bool made = !std::filesystem::exists(from.dir, ignored_);
                const bool there =
                    made ? each.find_first_not_of("./") == std::string::npos ||
                               std::filesystem::is_directory(dir, ignored_)
                         : std::filesystem::is_directory(dir, ignored_) &&
                               std::filesystem::is_directory(from.dir / each, ignored_);
                if (!both && dir != kNewPlace && !there) {
                    add_fallen(failed, {from});
                }
                if (from.fell) {
                    dir = without_name(dir);
                    if (dir.filename() == kGone && !under(kernel_dir(dir), work_.root)) {
                        add_fallen(failed, {from});
                        continue; // nothing of the user's is near: it stays where it is
                    }
                    // Up from the deepest level is any level, as nobody counted them.
                    for (auto up = from.dir; deepest(from.dir) && under(up, dir) && up != dir;
                         up = up.parent_path()) {
                        next.push_back({.dir = up, .guess = from.guess, .fell = true});
                    }
                }
                next.push_back({.dir = std::move(dir), .guess = from.guess, .fell = from.fell});
            }
        }
        keep(next);
        keep(failed);
        dirs = std::move(next);
        return failed;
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

    Found one(std::string_view name, const Words& w, const Words& args, bool spliced) {
        if (name == "rm" || name == "unlink" || name == "shred") {
            if (spliced) {
                return unseen(name);
            }
            return first_of(operands(args),
                            [&](const std::string& a) { return shell_target(name, a); });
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
        if (g->sub == "read-tree" && flag(g->args, 'u', "-u")) {
            return whole_tree(*g, what, false);
        }
        if (g->sub == "checkout-index" && flag(g->args, 'f', "--force")) {
            if (has(options(g->args), "--temp")) {
                return std::nullopt; // it makes files of new names
            }
            if (const auto prefix = value(g->args, "--prefix")) {
                return exported(*g, what, *prefix);
            }
            if (spliced || has(options(g->args), "--stdin")) {
                return unseen(what);
            }
            return flag(g->args, 'a', "--all") ? whole_tree(*g, what, false)
                                               : paths(*g, what, operands(g->args));
        }
        if (g->sub == "clone" || g->sub == "init" || g->sub == "worktree") {
            makes_checkout(*g);
            return std::nullopt;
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

    // `--option=value`, `--option value`.
    static std::optional<std::string> value(const Words& args, std::string_view option) {
        const auto all = options(args);
        const auto at =
            std::ranges::find_if(all, [&](const std::string& a) { return is_option(a, option); });
        if (at == all.end()) {
            return std::nullopt;
        }
        const auto eq = at->find('=');
        return eq != at->npos ? at->substr(eq + 1) : at + 1 == all.end() ? "" : *(at + 1);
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

    // A fixed start somewhere else (`/tmp/x-$i`) leads to none of the user's work, whatever the
    // shell puts behind it.
    [[nodiscard]] bool elsewhere(std::string_view word) const {
        const auto known = filled(word);
        return known.cut && std::ranges::all_of(known.values, [this](const std::string& start) {
                   std::error_code ec;
                   const auto fixed = std::filesystem::weakly_canonical(home_path(start), ec);
                   return !ec && home_path(start).is_absolute() && !has_blank(start) &&
                          !work_.root.native().starts_with(fixed.native()) &&
                          !under(fixed, work_.root);
               });
    }

    Found shell_target(std::string_view what, const std::string& word) {
        if (elsewhere(word)) {
            return std::nullopt;
        }
        const auto paths = spelled_out(word);
        return !paths ? unseen(what) : first_of(*paths, [&](const std::string& p) {
            // An absolute path that loses nothing from one place loses nothing from the next.
            if (loses_nothing_.contains(p)) {
                return Found{};
            }
            auto refused = no_copy_anywhere(what, p);
            refused = refused ? refused : target(what, p, Glob::shell);
            if (!refused && p.starts_with('/')) {
                loses_nothing_.insert(p);
            }
            return refused;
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
        look(1 + work_.files.size() / 64);
        if (lost_) {
            return too_long();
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

    // `git checkout-index --prefix=<prefix>`: from the top of its checkout it writes each file to
    // `<prefix><path>`, `./` in place.
    Found exported(const GitCall& g, std::string_view what, const std::string& prefix) {
        const auto each = spelled_out(prefix);
        if (!each) {
            return unseen(what);
        }
        const auto top = other_checkout(g) ? g.dir : work_.root;
        return first_of(each->empty() ? Words{""} : *each, [&](const std::string& p) {
            const auto name = p.rfind('/') + 1; // npos + 1 is 0
            const auto dir = (top / p.substr(0, name)).lexically_normal();
            // `../` and a `repo/x` of the index are the `x` of a checkout in `repo`. `../out` is
            // not the start of its path.
            const bool beside = under(work_.root, dir) && !under(dir, work_.root) &&
                                !work_.root.native().starts_with(dir.native() + p.substr(name));
            return beside ? std::nullopt : target(what, dir, Glob::pathspec);
        });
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

    // A checkout of its own that the line makes, for what `&&` joins to it.
    void makes_checkout(const GitCall& g) {
        static constexpr std::array<std::string_view, 16> kWithValue{"-b",
                                                                     "-B",
                                                                     "--branch",
                                                                     "--initial-branch",
                                                                     "--reason",
                                                                     "-o",
                                                                     "--origin",
                                                                     "-u",
                                                                     "--upload-pack",
                                                                     "--reference",
                                                                     "--depth",
                                                                     "-c",
                                                                     "-j",
                                                                     "--jobs",
                                                                     "--filter",
                                                                     "--template"};
        const auto words = operands(g.args, kWithValue);
        const std::size_t at = g.sub == "init" ? 0 : 1; // behind the URL, or `add`
        if (g.sub != "init" && words.empty()) {
            return;
        }
        std::string to = ".";
        if (at < words.size()) {
            to = words[at];
        } else if (g.sub == "clone") {
            const std::string_view url = words.front();
            const auto name = basename(url.substr(0, url.find_last_not_of('/') + 1));
            to = name.substr(0, name.ends_with(".git") ? name.size() - 4 : name.size());
        }
        const auto each = spelled_out(to);
        if (!each || each->size() != 1 || (g.sub == "worktree" && words.front() != "add")) {
            return;
        }
        const auto dir =
            std::filesystem::weakly_canonical(g.dir / home_path(each->front()), ignored_);
        std::error_code ec;
        if (g.sub == "init" || !std::filesystem::exists(dir, ec) ||
            std::filesystem::is_empty(dir, ec)) { // else git refuses
            made_.push_back(dir);
        }
    }

    // Is this a checkout with nothing of the user's: a worktree or a clone that the run made?
    [[nodiscard]] bool other_checkout(const GitCall& g) const {
        std::error_code ec;
        auto top = std::filesystem::weakly_canonical(g.dir, ec);
        const bool outside = !under(top, work_.root);
        while (!ec && !top.empty() && !std::ranges::contains(made_, top) &&
               !std::filesystem::exists(top / ".git", ec)) {
            if (top == top.parent_path()) {
                return outside; // a repository that is still to come, or none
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
        look(static_cast<std::size_t>(walked) / 64);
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

    Found written_over(std::string_view what, const std::vector<Redir>& redirects) {
        for (const auto& r : redirects | std::views::filter(truncates)) {
            if (auto refused = shell_target(what, r.target)) {
                return refused;
            }
        }
        return std::nullopt;
    }

    // ---- programs that delete what they find ----

    // `find $(x) -name y -delete`: what stands behind the `$(…)` was parsed as a command.
    Found cut_find(const Parsed& parsed, std::size_t at) {
        static constexpr std::array<std::string_view, 5> kTakes{
            "-delete", "rm", "unlink", "shred", "git"};
        const bool takes =
            std::ranges::any_of(std::views::iota(at, parsed.commands.size()), [&](std::size_t k) {
                const auto& w = parsed.commands[k];
                const bool its = k == at || (!w.empty() && w.front().starts_with('-'));
                return its && std::ranges::any_of(w, [](const auto& word) {
                           return std::ranges::contains(kTakes, word);
                       });
            });
        return takes ? unseen("find") : std::nullopt;
    }

    // What find is told, its variables filled in where the line says what they hold.
    [[nodiscard]] Words told(std::span<const std::string> args) const {
        Words out;
        for (const auto& arg : args) {
            const auto known = filled(arg);
            const bool fixed = !known.cut && std::ranges::none_of(known.values, has_blank);
            if (fixed || elsewhere(arg)) {
                std::ranges::copy(known.values, std::back_inserter(out));
            } else {
                out.push_back(arg);
            }
        }
        return out;
    }

    Found find(const Words& words) {
        const auto args = told(words);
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
                look(static_cast<std::size_t>(walked) / 64);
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
        look(1 + work_.files.size() / 64);
        if (lost_) {
            return too_long();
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
        look(static_cast<std::size_t>(walked) / 64);
        return std::nullopt;
    }

    // What `find -exec` or xargs runs.
    struct Runs {
        Words words{};       // from the program on
        bool takes = false;  // it deletes or reverts what it is handed, and nothing else
        bool hidden = false; // it does, but to more or other files than it is handed
    };

    static Runs runs(std::span<const std::string> args) {
        static constexpr std::array<std::string_view, 5> kTakes{
            "checkout", "restore", "clean", "rm", "checkout-index"};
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
            if (i < w.size() && basename(w[i]) == "find") {
                out.find = parsed.cut[at] ? nullptr : &w;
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
        const auto asked = told(std::span{*fed.find}.subspan(i + 1));
        const FindNames found{asked, dir_};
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

    static Redirect too_long() {
        return Redirect{
            "refused: this line goes through more directories, variables or shells than lol can "
            "follow, so it cannot see what it would delete or revert. Run what deletes or reverts "
            "in a call of its own, from the root, with the files named."};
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

    static std::string in_list(const std::vector<std::string>& files) {
        std::string out;
        for (const auto& file : files) {
            out += (out.empty() ? "" : ", ") + file;
        }
        return out;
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
        if (stand_.fell && work_.incomplete.empty()) {
            return Redirect{std::format(
                "refused: when the `cd` before it fails or is skipped, this {} runs in {} and "
                "loses the user's uncommitted work: {}. Join them with `&&`: `cd <dir> && …`.",
                what,
                dir_.native().contains(kGone) ? "another directory" : dir_.string(),
                in_list(files))};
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
        std::string moved; // as a call of its own, in the cwd, names them
        for (const auto& file : files) {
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
            in_list(files),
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
    bool guess_ = false; // Stand::guess of it
    bool again_ = false; // in the second round of a loop
    Stand stand_;
    std::map<std::string, std::filesystem::path, std::less<>> kernel_dirs_; // of each Stand::dir
    std::set<std::string, std::less<>> loses_nothing_;
    Runners runners_;
    mutable Looks looks_;
    mutable bool lost_ = false;               // the line is longer than anybody can follow
    std::vector<std::filesystem::path> made_; // the checkouts that the line made so far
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
                        const UserWork& work,
                        std::size_t* looks) {
    const auto line = places_named(command, false);
    Keeper keeper(where, work);
    const auto refused =
        keeper.check(line == command ? parsed : parse_commands(line), where.cwd, 0);
    if (looks != nullptr) {
        *looks = keeper.looks();
    }
    if (refused) {
        return *refused;
    }
    auto allow = std::move(keeper).allow();
    // Once more with the places it asks for (`$(git rev-parse --git-dir)`) known, for what git has
    // no copy of. That can only add a copy, or refuse the checkout as a whole: it lets nothing go.
    const auto named = places_named(command, true);
    if (named == command && !command.contains("PWD")) {
        return allow;
    }
    const UserWork no_files{.root = work.root};
    Keeper again(where, no_files, true);
    if (const auto too = again.check(parse_commands(named), where.cwd, 0)) {
        return *too;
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
