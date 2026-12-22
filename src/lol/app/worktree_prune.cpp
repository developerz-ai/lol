#include "lol/app/log.hpp"
#include "lol/app/worktree.hpp"
#include "lol/app/worktree_git.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <sstream>
#include <system_error>
#include <unordered_set>

// Merged worktrees moved out of the way (07-storage.md § worktrees): what one would lose, and the
// trash. Nothing here deletes a worktree or a branch.
namespace lol::app {

namespace fs = std::filesystem;

using worktrees::git;
using worktrees::git_ok;
using worktrees::main_checkout;
using worktrees::read_if_exists;
using worktrees::shell_word;
using worktrees::trim;

namespace {

constexpr std::string_view kTrash = ".trash";

struct Listed {
    fs::path path;
    std::string head;
    std::string branch; // without refs/heads/; empty = detached
};

std::expected<std::vector<Listed>, Error> list_worktrees(const fs::path& root,
                                                         const RunCommand& run) {
    auto out = git_ok(run, root, {"worktree", "list", "--porcelain"});
    if (!out) {
        return std::unexpected(out.error());
    }
    std::vector<Listed> listed;
    std::istringstream lines(*out);
    for (std::string line; std::getline(lines, line);) {
        if (line.starts_with("worktree ")) {
            listed.push_back(Listed{.path = fs::path{line.substr(9)}, .head = {}, .branch = {}});
        } else if (!listed.empty() && line.starts_with("HEAD ")) {
            listed.back().head = line.substr(5);
        } else if (!listed.empty() && line.starts_with("branch refs/heads/")) {
            listed.back().branch = line.substr(18);
        }
    }
    return listed;
}

// Every process's working directory that this user may see: a shell or an editor left inside a
// worktree can save there at any moment. Read once per prune, not once per worktree.
std::vector<fs::path> process_cwds() {
    std::vector<fs::path> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator("/proc", ec)) {
        const auto name = entry.path().filename().string();
        if (name.empty() ||
            !std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; })) {
            continue;
        }
        std::error_code link_ec;
        auto cwd = fs::read_symlink(entry.path() / "cwd", link_ec);
        if (!link_ec) { // else gone, or another user's: not ours to see
            out.push_back(std::move(cwd));
        }
    }
    return out;
}

bool any_inside(const std::vector<fs::path>& cwds, const fs::path& dir) {
    std::error_code ec;
    const auto real = fs::weakly_canonical(dir, ec);
    return !ec && std::ranges::any_of(cwds, [&](const fs::path& cwd) {
        const auto rel = cwd.lexically_relative(real);
        return !rel.empty() && *rel.begin() != ".."; // `..cache` is a name inside it
    });
}

bool same_bytes(const fs::path& a, const fs::path& b) {
    auto x = read_if_exists(a);
    auto y = read_if_exists(b);
    std::error_code ec;
    return x && y && fs::exists(b, ec) && *x == *y;
}

// CMake's and Ninja's own files at the top of a build tree: a configure or a build writes each.
constexpr std::array<std::string_view, 7> kBuildFiles{"CMakeCache.txt",
                                                      "build.ninja",
                                                      ".ninja_deps",
                                                      ".ninja_log",
                                                      "cmake_install.cmake",
                                                      "compile_commands.json",
                                                      "CTestTestfile.cmake"};

// What the build trees of one worktree make again, each tree's .ninja_log read once. A build tree
// is a directory holding CMakeCache.txt or build.ninja; a file outside one is made by nothing.
class BuildProducts {
public:
    explicit BuildProducts(fs::path tree) : tree_(std::move(tree)) {}

    // Is there evidence the worktree's file `rel` is made again by the nearest build tree above
    // it: an output its .ninja_log lists, or one of CMake's or Ninja's own files at its root? A
    // directory's name is no evidence: `Testing/notes.txt` may be someone's.
    bool made(const fs::path& rel) {
        std::error_code ec;
        for (auto dir = rel.parent_path();; dir = dir.parent_path()) {
            const auto at = tree_ / dir;
            if (fs::is_regular_file(at / "CMakeCache.txt", ec) ||
                fs::is_regular_file(at / "build.ninja", ec)) {
                const auto inside = dir.empty() ? rel : rel.lexically_relative(dir);
                const auto name = inside.generic_string();
                return std::ranges::find(kBuildFiles, name) != kBuildFiles.end() ||
                       outputs(dir).contains(name);
            }
            if (dir.empty()) {
                return false;
            }
        }
    }

private:
    // The outputs .ninja_log names (its 4th tab-separated field), relative to the build tree.
    const std::unordered_set<std::string>& outputs(const fs::path& dir) {
        auto [it, fresh] = logs_.try_emplace(dir);
        if (!fresh) {
            return it->second;
        }
        std::ifstream log(tree_ / dir / ".ninja_log");
        for (std::string line; std::getline(log, line);) {
            if (line.starts_with('#')) {
                continue;
            }
            std::string_view rest = line;
            for (int field = 0; field < 3 && rest.contains('\t'); ++field) {
                rest.remove_prefix(rest.find('\t') + 1);
            }
            const auto output = rest.substr(0, rest.find('\t'));
            if (!output.empty() && output.size() < rest.size()) { // a 5th field: a whole line
                it->second.insert(fs::path{output}.lexically_normal().generic_string());
            }
        }
        return it->second;
    }

    fs::path tree_;
    std::map<fs::path, std::unordered_set<std::string>> logs_;
};

// lol's own scratch (decision 004): its logs and leftovers, made again by the next run. Not what
// the guards moved to `kept/` so that it would not be lost.
bool lol_scratch(std::string_view rel) {
    return rel.starts_with("tmp/lol/") && !rel.starts_with("tmp/lol/kept/");
}

// Never let go, wherever it sits, scratch or build tree: a secret (`.env*`) or what the guards
// kept.
bool never_disposable(const fs::path& rel) {
    // Any component: a file under `.env.d/` is as secret as `.env` itself.
    return std::ranges::any_of(
               rel, [](const fs::path& part) { return part.string().starts_with(".env"); }) ||
           rel.generic_string().starts_with("tmp/lol/kept/");
}

bool proven(const fs::path& rel, BuildProducts& products) {
    return lol_scratch(rel.generic_string()) || products.made(rel);
}

// The first file in the ignored `rel` (a dir ends with '/') that nothing proves made again, or that
// must never go (an `.env*`, a kept file); `rel` itself when the walk fails part way; nullopt when
// every file in it is proven. Links are not followed. The one `.env*` that may go: the top-level
// one lol -w copied in, while the main checkout still has the same bytes.
std::optional<std::string> lost_ignored(const fs::path& tree,
                                        const fs::path& repo_root,
                                        std::string_view rel,
                                        BuildProducts& products) {
    if (!rel.contains('/') && rel.starts_with(".env") && tree != repo_root &&
        same_bytes(tree / std::string{rel}, repo_root / std::string{rel})) {
        return std::nullopt;
    }
    const auto lost = [&](const fs::path& file) {
        return never_disposable(file) || !proven(file, products);
    };
    if (!rel.ends_with('/')) {
        return lost(fs::path{rel}) ? std::optional<std::string>{rel} : std::nullopt;
    }
    std::error_code ec;
    for (fs::recursive_directory_iterator it(tree / std::string{rel}, ec), end; !ec && it != end;
         it.increment(ec)) {
        const bool dir = it->is_directory(ec) && !it->is_symlink(ec);
        if (ec) {
            break;
        }
        if (const auto file = it->path().lexically_relative(tree); !dir && lost(file)) {
            return file.generic_string();
        }
    }
    return ec ? std::optional<std::string>{rel} : std::nullopt;
}

bool is_merged_head(const PruneOptions& options, std::string_view head) {
    return std::ranges::any_of(options.merged_heads, [&](const std::string& h) {
        return h.size() >= 7 && head.starts_with(h);
    });
}

// The exclusive flock of a worktree's directory, when no live agent holds its shared one (the
// Worktrees lease): held while the worktree is moved, so no agent opens it meanwhile. nullopt =
// a live agent holds it. A directory that cannot be locked (NFS) counts as free: the other checks
// still apply.
std::optional<tools::UniqueFd> lock_unless_live(const fs::path& dir) {
    tools::UniqueFd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (fd.get() < 0) {
        return fd;
    }
    int locked = ::flock(fd.get(), LOCK_EX | LOCK_NB);
    while (locked != 0 && errno == EINTR) {
        locked = ::flock(fd.get(), LOCK_EX | LOCK_NB);
    }
    if (locked != 0 && errno == EWOULDBLOCK) {
        return std::nullopt;
    }
    return fd;
}

// The tracked files of `tree` whose changes no status shows: assume-unchanged or skip-worktree.
std::expected<std::vector<std::string>, Error> unwatched_files(const fs::path& tree,
                                                               const RunCommand& run) {
    auto listed = git_ok(run, tree, {"ls-files", "-z", "-v"}); // `<tag> <path>`
    if (!listed) {
        return std::unexpected(listed.error());
    }
    std::vector<std::string> out;
    for (const auto part : std::views::split(std::string_view{*listed}, '\0')) {
        const std::string_view line{part};
        if (line.size() > 2 &&
            (line.front() == 'S' || (line.front() >= 'a' && line.front() <= 'z'))) {
            out.emplace_back(line.substr(2));
        }
    }
    return out;
}

// What removing the worktree at `tree` would lose: the first changed, untracked or ignored path
// nothing proves made again; nullopt = nothing.
std::expected<std::optional<std::string>, Error>
lost_with(const fs::path& repo_root, const fs::path& tree, const RunCommand& run) {
    // -z: raw paths; --ignored: what git ignores is listed too, each ignored dir once; untracked
    // files whatever the user's status.showUntrackedFiles says.
    auto status =
        git_ok(run, tree, {"status", "--porcelain", "-z", "--ignored", "--untracked-files=normal"});
    if (!status) {
        return std::unexpected(status.error());
    }
    BuildProducts products{tree};
    std::string_view rest = *status;
    while (!rest.empty()) {
        const auto record = rest.substr(0, rest.find('\0'));
        rest.remove_prefix(std::min(rest.size(), record.size() + 1));
        if (record.size() < 4) {
            continue;
        }
        const auto code = record.substr(0, 2);
        const auto rel = record.substr(3);
        if (code[0] == 'R' || code[0] == 'C') {
            rest.remove_prefix(std::min(rest.size(), rest.find('\0') + 1)); // the old side
        }
        if (code == "!!") {
            if (const auto lost = lost_ignored(tree, repo_root, rel, products)) {
                return std::optional<std::string>{std::format("ignored {} would be lost", *lost)};
            }
            continue;
        }
        const auto* what = code == "??" ? "untracked" : "changed";
        return std::optional<std::string>{std::format("{} {} would be lost", what, rel)};
    }
    auto unwatched = unwatched_files(tree, run);
    if (!unwatched) {
        return std::unexpected(unwatched.error());
    }
    for (const auto& rel : *unwatched) {
        std::error_code ec;
        if (fs::symlink_status(tree / rel, ec).type() != fs::file_type::not_found) {
            return std::optional<std::string>{std::format(
                "{} would be lost: git was told not to look at it (assume-unchanged)", rel)};
        }
    }
    return std::optional<std::string>{};
}

// A commit made on no branch: in this worktree's own history of HEAD (its reflog, which goes with
// it), in no ref's and not in its branch's. What a rebase made on its way is not one.
std::expected<std::optional<std::string>, Error>
stray_commit(const fs::path& tree, const std::string& branch, const RunCommand& run) {
    auto head = git_ok(run, tree, {"reflog", "show", "--format=%H %gs", "HEAD"});
    auto own = git_ok(run, tree, {"reflog", "show", "--format=%H", "refs/heads/" + branch});
    if (!head || !own) {
        return std::unexpected(!head ? head.error() : own.error());
    }
    std::set<std::string, std::less<>> known;
    for (const auto line : std::views::split(std::string_view{*own}, '\n')) {
        known.emplace(std::string_view{line});
    }
    std::set<std::string, std::less<>> unknown;
    for (const auto part : std::views::split(std::string_view{*head}, '\n')) {
        const std::string_view line{part};
        const auto sha = line.substr(0, line.find(' '));
        if (!sha.empty() && !line.substr(sha.size()).starts_with(" rebase") &&
            !known.contains(sha)) {
            unknown.emplace(sha);
        }
    }
    if (unknown.empty()) {
        return std::optional<std::string>{};
    }
    std::vector<std::string> args{"rev-list", "--max-count=1", "--ignore-missing"};
    args.insert(args.end(), unknown.begin(), unknown.end());
    args.insert(args.end(), {"--not", "--all"});
    std::ranges::copy_if(known, std::back_inserter(args), [](const auto& k) { return !k.empty(); });
    auto stray = git(run, tree, args);
    if (!stray) {
        return std::unexpected(stray.error());
    }
    const auto sha = trim(stray->out);
    if (stray->exit != 0) {
        return std::optional<std::string>{
            std::format("its commits on no branch cannot be listed: {}", trim(stray->err))};
    }
    return sha.empty() ? std::optional<std::string>{}
                       : std::optional<std::string>{std::format(
                             "commit {} is on no branch: only this worktree's history has it",
                             sha.substr(0, 12))};
}

// What removing `wt` would lose: a commit on no branch, or a file; nullopt = nothing.
std::expected<std::optional<std::string>, Error>
lost_by_removal(const fs::path& root, const Listed& wt, const RunCommand& run) {
    if (auto stray = stray_commit(wt.path, wt.branch, run); !stray || stray->has_value()) {
        return stray;
    }
    return lost_with(root, wt.path, run);
}

// How the user removes `wt`. Only for one lost_by_removal() found nothing in: git refuses while a
// tracked file is changed or an untracked one is there, but it deletes ignored files unasked.
std::string removal_advice(const fs::path& root, const Listed& wt) {
    const auto git_root = "git -C " + shell_word(root.string());
    auto line = std::format("{} worktree remove {}", git_root, shell_word(wt.path.string()));
    if (wt.branch.starts_with("lol/")) { // any other is the user's own
        line += std::format(" && {} branch -d {}", git_root, shell_word(wt.branch));
    }
    return std::format(
        "Nothing in it would be lost as it is now; git deletes ignored files without "
        "asking, so look again if it was used since. Remove it: {}",
        line);
}

// Why `wt` must stay; nullopt = nothing in it is lost by removing it. `cwds`: process_cwds().
std::expected<std::optional<std::string>, Error> keep_reason(const fs::path& repo_root,
                                                             const Listed& wt,
                                                             const std::optional<std::string>& base,
                                                             const PruneOptions& options,
                                                             const std::vector<fs::path>& cwds,
                                                             const RunCommand& run) {
    if (wt.branch.empty()) {
        return std::optional<std::string>{"a detached HEAD: its commits may be on no branch"};
    }
    if (options.in_use && options.in_use(wt.path)) {
        return std::optional<std::string>{"a live session holds it"};
    }
    if (any_inside(cwds, wt.path)) {
        return std::optional<std::string>{"a process is running inside it"};
    }
    bool ancestor = false;
    if (base) {
        auto merged = worktrees::is_ancestor(run, repo_root, wt.head, *base);
        if (!merged) {
            return std::unexpected(merged.error());
        }
        ancestor = *merged;
    }
    const bool forge = is_merged_head(options, wt.head);
    if (!ancestor && !forge) {
        return std::optional<std::string>{
            std::format("{} is not merged{}", wt.branch, base ? " into " + *base : "")};
    }
    if (auto lost = lost_by_removal(repo_root, wt, run); !lost || lost->has_value()) {
        return lost;
    }
    if (!forge && !worktrees::has_own_commits(wt.path, wt.branch, run)) {
        return std::optional<std::string>{
            std::format("{} has no commits of its own yet: work not started is not merged. {}",
                        wt.branch,
                        removal_advice(repo_root, wt))};
    }
    return std::optional<std::string>{};
}

// Why git will neither move nor remove `tree` unforced: a submodule checked out in it. nullopt
// = none. Said up front, so the worktree stays with a reason a person can act on.
std::expected<std::optional<std::string>, Error> submodules_in(const fs::path& tree,
                                                               const RunCommand& run) {
    std::error_code ec;
    if (!fs::exists(tree / ".gitmodules", ec)) {
        return std::optional<std::string>{};
    }
    auto status = git_ok(run, tree, {"submodule", "status"});
    if (!status) {
        return std::unexpected(status.error());
    }
    std::istringstream lines(*status);
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.front() != '-') { // '-' = not checked out
            return std::optional<std::string>{
                "its submodules are checked out, and git moves no such worktree"};
        }
    }
    return std::optional<std::string>{};
}

// What one prune pass knows of the repo.
struct PruneScope {
    fs::path root; // real path: git names worktrees by theirs
    fs::path trash;
    std::optional<std::string> base;
    std::vector<fs::path> cwds; // process_cwds()
    const PruneOptions& options;
    const RunCommand& run;
};

// Moves a worktree that is safe to lose into the trash: its new path, or why it stays.
std::expected<fs::path, std::string> quarantine(const PruneScope& at, Listed wt) {
    const auto held = lock_unless_live(wt.path);
    if (!held) {
        return std::unexpected("a live agent holds it");
    }
    // As it is under the lock: a commit may be younger than the list.
    const auto head = git_ok(at.run, wt.path, {"rev-parse", "HEAD"});
    const auto branch = git_ok(at.run, wt.path, {"branch", "--show-current"});
    if (!head || !branch) {
        return std::unexpected(!head ? head.error().message : branch.error().message);
    }
    wt.head = trim(*head);
    wt.branch = trim(*branch);
    auto why = keep_reason(at.root, wt, at.base, at.options, at.cwds, at.run);
    if (!why) {
        return std::unexpected(why.error().message);
    }
    if (auto reason = std::move(*why)) {
        return std::unexpected(std::move(*reason));
    }
    auto pinned = submodules_in(wt.path, at.run);
    if (!pinned) {
        return std::unexpected(pinned.error().message);
    }
    if (auto reason = std::move(*pinned)) {
        return std::unexpected(std::move(*reason));
    }
    std::error_code ec;
    fs::create_directories(at.trash, ec);
    if (ec) {
        return std::unexpected(
            std::format("cannot create {}: {}", at.trash.string(), ec.message()));
    }
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    const auto to = at.trash / std::format("{}-{}", secs, wt.path.filename().string());
    // `worktree move` keeps git's record of it: `git worktree move` back restores it whole.
    if (auto moved = git_ok(at.run, at.root, {"worktree", "move", wt.path.string(), to.string()});
        !moved) {
        return std::unexpected(moved.error().message); // another prune may have moved it first
    }
    // Its name is free again: a new `lol -w <name>` starts a fresh lol/<name>, while the trashed
    // one keeps its work, and its reflog, on lol/trash/<secs>-<name>.
    if (const auto name = wt.path.filename().string(); wt.branch == "lol/" + name) {
        if (auto renamed =
                git_ok(at.run,
                       at.root,
                       {"branch", "-m", wt.branch, std::format("lol/trash/{}-{}", secs, name)});
            !renamed) {
            log::warn("worktrees: {}", renamed.error().message);
        }
    }
    return to;
}

} // namespace

std::expected<PruneReport, Error>
prune_worktrees(const fs::path& repo_root, const PruneOptions& options, const RunCommand& run) {
    std::error_code ec;
    auto root = fs::weakly_canonical(main_checkout(repo_root, run), ec);
    if (ec) {
        root = repo_root;
    }
    auto listed = list_worktrees(root, run);
    if (!listed) {
        return std::unexpected(listed.error());
    }
    const auto home = root / ".claude" / "worktrees";
    const PruneScope at{.root = root,
                        .trash = home / std::string{kTrash},
                        .base = worktrees::base_ref(root, options.base, run),
                        .cwds = process_cwds(),
                        .options = options,
                        .run = run};
    // A failure on one worktree (git refused, another prune moved it first, a stop request) keeps
    // that one and goes on: the report says why.
    PruneReport report;
    const auto keep = [&report](const fs::path& path, std::string why) {
        log::info("worktrees: {} stays: {}", path.string(), why);
        report.kept.emplace_back(path, std::move(why));
    };
    for (const auto& wt : *listed) {
        if (wt.path.parent_path() == at.trash) {
            const auto lost = lost_by_removal(root, wt, run);
            const auto what = lost ? lost->value_or("") : lost.error().message;
            keep(wt.path,
                 "it is in the trash, and lol deletes no worktree. " +
                     (what.empty() ? removal_advice(root, wt)
                                   : std::format("Look at it before you do: {}", what)));
            continue;
        }
        const auto rel = wt.path.lexically_relative(home);
        if (rel.empty() || rel.native().starts_with("..") ||
            std::distance(rel.begin(), rel.end()) != 1 || rel.native().starts_with(".")) {
            continue; // the main checkout, or a worktree elsewhere
        }
        if (auto moved = quarantine(at, wt)) {
            report.quarantined.push_back(std::move(*moved));
        } else {
            keep(wt.path, std::move(moved.error()));
        }
    }
    return report;
}

} // namespace lol::app
