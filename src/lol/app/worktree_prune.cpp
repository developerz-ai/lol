#include "lol/app/log.hpp"
#include "lol/app/worktree.hpp"
#include "lol/app/worktree_evidence.hpp"
#include "lol/app/worktree_git.hpp"
#include "lol/app/worktree_trash.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <sstream>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// Merged worktrees moved out of the way (07-storage.md § worktrees): what one would lose, and the
// move to the trash, which worktree_trash.cpp empties. Nothing here deletes a file or a branch.
namespace lol::app {

namespace fs = std::filesystem;

using worktrees::Evidence;
using worktrees::git_ok;
using worktrees::Listed;
using worktrees::main_checkout;
using worktrees::trim;

namespace {

// A worktree nobody has committed in for this long after it was made is one that was given up: a
// worker that failed at once, a name typed and forgotten.
constexpr std::chrono::days kGivenUp{14};

// How long ago HEAD last moved in the worktree at `tree`: its making, a switch, a commit. Not the
// index: a look at the status writes that. nullopt = not known.
std::optional<std::chrono::system_clock::duration> head_still_for(
    const fs::path& tree, std::chrono::system_clock::time_point now, const RunCommand& run) {
    const auto git_dir = worktrees::rev_parse_path(run, tree, "--git-dir");
    struct stat st{};
    if (!git_dir || !*git_dir || ::stat((**git_dir / "logs" / "HEAD").c_str(), &st) != 0) {
        return std::nullopt;
    }
    return now - std::chrono::system_clock::from_time_t(st.st_mtim.tv_sec);
}

// The first file in the ignored `rel` (a dir ends with '/') that nothing proves is no only copy;
// nullopt when every file in it is proven.
std::optional<std::string> lost_ignored(const fs::path& tree,
                                        std::string_view rel,
                                        Evidence& evidence,
                                        const std::stop_token& stop) {
    std::optional<std::string> lost;
    const auto look = [&](const fs::path& file) {
        if (!evidence.again(file)) {
            lost = file.generic_string();
        }
        return !lost && !stop.stop_requested();
    };
    if (rel.ends_with('/')) {
        worktrees::each_file(tree, fs::path{rel}, look);
    } else {
        (void)look(fs::path{rel});
    }
    return lost;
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
// nothing says is made again; nullopt = none found.
std::expected<std::optional<std::string>, Error> lost_with(const fs::path& repo_root,
                                                           const fs::path& tree,
                                                           const PruneOptions& options,
                                                           const RunCommand& run) {
    // -z: raw paths; --ignored: what git ignores is listed too, each ignored dir once; untracked
    // files whatever the user's status.showUntrackedFiles says.
    auto status =
        git_ok(run, tree, {"status", "--porcelain", "-z", "--ignored", "--untracked-files=normal"});
    if (!status) {
        return std::unexpected(status.error());
    }
    std::vector<std::string_view> ignored;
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
            ignored.push_back(rel);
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
    if (!ignored.empty()) {
        auto committed = worktrees::files_of(tree, "HEAD", run);
        if (!committed) {
            return std::unexpected(
                Error{.exit = Exit::stopped, .message = std::move(committed.error()), .fix = {}});
        }
        Evidence evidence{tree, repo_root, std::move(*committed), options, run};
        // A gigabyte is read only when nothing cheaper keeps the worktree: it may stay for a year.
        evidence.read_later();
        do {
            for (const auto rel : ignored) {
                const auto lost = lost_ignored(tree, rel, evidence, options.stop);
                if (options.stop.stop_requested()) { // half a look proves nothing
                    return std::optional<std::string>{"lol ended while it looked through it"};
                }
                if (lost) {
                    return std::optional<std::string>{
                        std::format("ignored {} would be lost", *lost)};
                }
            }
        } while (evidence.read_owed());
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

// Why `wt` must stay; nullopt = it may go to the trash.
std::expected<std::optional<std::string>, Error> keep_reason(const fs::path& repo_root,
                                                             const Listed& wt,
                                                             const std::optional<std::string>& base,
                                                             const PruneOptions& options,
                                                             const RunCommand& run) {
    if (wt.branch.empty()) {
        return std::optional<std::string>{"a detached HEAD: its commits may be on no branch"};
    }
    if (options.in_use && options.in_use(wt.path)) {
        return std::optional<std::string>{"a live session holds it"};
    }
    if (!base) {
        return std::optional<std::string>{std::format("{} is not merged", wt.branch)};
    }
    const auto merged = worktrees::landed(run, repo_root, wt.head, *base);
    if (!merged) {
        return std::unexpected(merged.error());
    }
    if (!*merged) {
        return std::optional<std::string>{
            std::format("{} is not merged into {}", wt.branch, *base)};
    }
    if (const auto begun = worktrees::work_begun(wt.path, wt.branch, run);
        begun != worktrees::Begun::yes &&
        (begun == worktrees::Begun::unknown ||
         head_still_for(wt.path, options.now, run)
                 .value_or(std::chrono::system_clock::duration::zero()) < kGivenUp)) {
        return std::optional<std::string>{std::format(
            "{} has no commits of its own yet: work not started is not merged", wt.branch)};
    }
    if (auto stray = worktrees::stray_commit(wt.path, wt.branch, run);
        !stray || stray->has_value()) {
        return stray;
    }
    if (auto pinned = submodules_in(wt.path, run); !pinned || pinned->has_value()) {
        return pinned;
    }
    return lost_with(repo_root, wt.path, options, run);
}

// What one prune pass knows of the repo.
struct PruneScope {
    fs::path root; // real path: git names worktrees by theirs
    fs::path trash;
    std::optional<std::string> base;
    const PruneOptions& options;
    const RunCommand& run;
};

// Moves a worktree that is safe to lose into the trash: its new path, or why it stays.
std::expected<fs::path, std::string> quarantine(const PruneScope& at, Listed wt) {
    const auto held = worktrees::lock_unless_live(
        tools::UniqueFd(::open(wt.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)));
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
    auto why = keep_reason(at.root, wt, at.base, at.options, at.run);
    if (!why) {
        return std::unexpected(why.error().message);
    }
    if (auto reason = std::move(*why)) {
        return std::unexpected(std::move(*reason));
    }
    std::error_code ec;
    fs::create_directories(at.trash, ec);
    if (ec) {
        return std::unexpected(
            std::format("cannot create {}: {}", at.trash.string(), ec.message()));
    }
    const auto secs =
        std::chrono::duration_cast<std::chrono::seconds>(at.options.now.time_since_epoch()).count();
    const auto to = at.trash / std::format("{}-{}", secs, wt.path.filename().string());
    // Under the lock of whoever opens one: it would look for this one's directory, or its branch,
    // in the middle of the move.
    const auto opening = worktrees::lock_unless_live(tools::UniqueFd(
        ::open(at.trash.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)));
    if (!opening) {
        return std::unexpected("another lol opens a worktree right now");
    }
    if (auto reason = worktrees::in_use_now(wt.path, wt.head, at.run)) {
        return std::unexpected(std::move(*reason));
    }
    // `worktree move` keeps git's record of it: `git worktree move` back restores it whole.
    if (auto moved = git_ok(at.run, at.root, {"worktree", "move", wt.path.string(), to.string()});
        !moved) {
        return std::unexpected(moved.error().message); // another prune may have moved it first
    }
    worktrees::free_name(at.root, to, wt.branch, at.run);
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
    auto listed = worktrees::list_worktrees(root, run);
    if (!listed) {
        return std::unexpected(listed.error());
    }
    const auto home = root / ".claude" / "worktrees";
    const PruneScope at{.root = root,
                        .trash = home / std::string{worktrees::kTrash},
                        .base = worktrees::base_ref(root, options.base, run),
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
            // A kill may have come between the move and this.
            worktrees::free_name(root, wt.path, wt.branch, run);
            if (auto done = worktrees::empty_trashed(root, wt.path, options, run)) {
                log::info("worktrees: {} is gone from the trash: {}", wt.path.string(), *done);
                report.emptied.push_back(wt.path);
            } else {
                keep(wt.path, std::move(done.error()));
            }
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
    for (fs::directory_iterator it(at.trash, ec), end; !ec && it != end; it.increment(ec)) {
        const auto known = [&](const auto& paths) {
            return std::ranges::contains(paths, it->path());
        };
        if (!known(*listed | std::views::transform(&Listed::path)) && !known(report.quarantined)) {
            keep(it->path(), "git has no worktree there");
        }
    }
    return report;
}

} // namespace lol::app
