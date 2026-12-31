#include "lol/app/log.hpp"
#include "lol/app/worktree.hpp"
#include "lol/app/worktree_git.hpp"

#include <algorithm>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Stacked branches: a PR of the run merged, and the branches built on it follow its base.
namespace lol::app {

namespace fs = std::filesystem;

using worktrees::git;
using worktrees::git_ok;
using worktrees::is_ancestor;
using worktrees::merge_head;
using worktrees::shell_word;
using worktrees::trim;

namespace {

// An ignored path of `tree` that merging `incoming` would overwrite: one that is, lies under or
// lies over a path the incoming side adds. nullopt = none. Looked for first: a merge that is no
// fast-forward deletes it whatever --no-overwrite-ignore says.
std::expected<std::optional<std::string>, Error>
ignored_overwritten(const fs::path& tree, const std::string& incoming, const RunCommand& run) {
    // --no-renames: a file the base renames onto an ignored path is an add of that path here.
    auto added =
        git_ok(run,
               tree,
               {"diff", "--name-only", "-z", "--no-renames", "--diff-filter=A", "HEAD", incoming});
    if (!added) {
        return std::unexpected(added.error());
    }
    if (added->empty()) {
        return std::optional<std::string>{};
    }
    // --directory: an ignored directory once, not every file in it.
    auto ignored =
        git_ok(run,
               tree,
               {"ls-files", "-z", "--others", "--ignored", "--exclude-standard", "--directory"});
    if (!ignored) {
        return std::unexpected(ignored.error());
    }
    std::set<std::string, std::less<>> here;
    for (const auto part : std::views::split(std::string_view{*ignored}, '\0')) {
        if (const std::string_view p{part}; !p.empty()) {
            here.emplace(p.substr(0, p.size() - (p.ends_with('/') ? 1 : 0)));
        }
    }
    // A file or a directory, on either side: only the names count. Looked up, no pair compared.
    for (const auto part : std::views::split(std::string_view{*added}, '\0')) {
        const std::string_view path{part};
        if (path.empty()) {
            continue;
        }
        for (std::size_t end = 0; end != std::string_view::npos;) { // `a`, `a/b`, then all of it
            end = path.find('/', end + 1);
            if (const auto at = here.find(path.substr(0, end)); at != here.end()) {
                return std::optional<std::string>{*at};
            }
        }
        const auto as_dir = std::string{path} + '/';
        if (const auto under = here.lower_bound(as_dir);
            under != here.end() && under->starts_with(as_dir)) {
            return std::optional<std::string>{*under};
        }
    }
    return std::optional<std::string>{};
}

// Is `commit`, in the history of `base`, one its branch went through itself, not one a merge
// brought in? Told by the oldest commit after it on the way back from the tip.
std::expected<bool, Error> on_mainline(const fs::path& tree,
                                       const std::string& commit,
                                       const std::string& base,
                                       const RunCommand& run) {
    auto in_base = is_ancestor(run, tree, commit, base);
    if (!in_base || !*in_base) {
        return in_base;
    }
    auto since = git_ok(run,
                        tree,
                        {"log",
                         "--first-parent",
                         "--no-show-signature",
                         "--format=%P",
                         std::format("{}..{}", commit, base)});
    if (!since) {
        return std::unexpected(since.error());
    }
    const auto lines = trim(*since);
    if (lines.empty()) {
        return true; // the tip itself
    }
    const auto last = lines.substr(lines.rfind('\n') + 1); // npos + 1 = 0: the only line
    return last.substr(0, last.find(' ')) == commit;
}

// Does `tree`'s branch hold a commit that is `merged`'s own: shared with it, on neither the base's
// way nor in a PR that landed before (two PRs built on one that landed are not a stack)?
std::expected<bool, Error> shares_own_commit(const fs::path& tree,
                                             const std::string& base,
                                             const MergedPr& merged,
                                             const RunCommand& run) {
    // --all: branches that both merged the base later share that merge too, and it is not theirs.
    auto shared = git(run, tree, {"merge-base", "--all", "HEAD", merged.head});
    if (!shared) {
        return std::unexpected(shared.error());
    }
    for (const auto part : std::views::split(trim(shared->out), '\n')) {
        const std::string commit{std::string_view{part}};
        if (commit.empty()) {
            continue;
        }
        auto mainline = on_mainline(tree, commit, base, run);
        if (!mainline) {
            return std::unexpected(mainline.error());
        }
        const bool landed = std::ranges::any_of(merged.landed_before, [&](const std::string& pr) {
            const auto in_it = is_ancestor(run, tree, commit, pr);
            return in_it && *in_it;
        });
        if (!*mainline && !landed) {
            return true;
        }
    }
    return false;
}

// Does `tree`'s branch hold `head` only because it was cut from the base (or merged it) after the
// PR landed there? Then it follows the base already.
std::expected<bool, Error> came_with_base(const fs::path& tree,
                                          const std::string& base,
                                          const std::string& head,
                                          const RunCommand& run) {
    auto shared = git(run, tree, {"merge-base", "--all", "HEAD", base});
    if (!shared) {
        return std::unexpected(shared.error());
    }
    for (const auto part : std::views::split(trim(shared->out), '\n')) {
        const std::string commit{std::string_view{part}};
        const auto has_it = is_ancestor(run, tree, head, commit);
        if (commit.empty() || !has_it || !*has_it) {
            continue;
        }
        if (auto mainline = on_mainline(tree, commit, base, run); !mainline || *mainline) {
            return mainline;
        }
    }
    return false;
}

// `head` as a commit of this repo, asked of the remote when it is not here: the forge moves a PR's
// head itself (its update button). False: it cannot be had.
bool have_commit(const fs::path& tree, const std::string& head, const RunCommand& run) {
    const auto here = [&] {
        const auto r = git(run, tree, {"cat-file", "-e", head + "^{commit}"});
        return r && r->exit == 0;
    };
    // Read from a tool's text: only a commit's id goes to git, never an option or another ref.
    if (!std::ranges::all_of(
            head, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) {
        return false;
    }
    if (here()) {
        return true;
    }
    if (auto fetched = git_ok(run, tree, {"fetch", "--quiet", "origin", head}); !fetched) {
        log::warn("worktrees: {}", fetched.error().message);
        return false;
    }
    return here();
}

// The merge of `incoming` into `tree`'s branch, made in git's object store: index and worktree are
// not touched.
struct Ahead {
    std::string merged;    // the tree it makes, with what git moves into a renamed directory
    std::string conflicts; // for the error: a few files, then how many more; empty: none
};

// nullopt: this git cannot tell (before 2.38).
std::optional<Ahead>
look_ahead(const fs::path& tree, const std::string& incoming, const RunCommand& run) {
    constexpr std::size_t kNamed = 5;
    const auto r =
        git(run,
            tree,
            {"merge-tree", "--write-tree", "-z", "--name-only", "--no-messages", "HEAD", incoming});
    if (!r || (r->exit != 0 && r->exit != 1) || r->out.empty()) { // 1 with no output: no merge
        return std::nullopt;
    }
    const auto end = std::min(r->out.find('\0'), r->out.size());
    Ahead out{.merged = r->out.substr(0, end), .conflicts = {}};
    std::size_t n = 0;
    for (const auto part : std::views::split(std::string_view{r->out}.substr(end), '\0')) {
        if (const std::string_view file{part}; !file.empty() && ++n <= kNamed) {
            out.conflicts += out.conflicts.empty() ? " in " : ", ";
            out.conflicts += file;
        }
    }
    if (n > kNamed) {
        out.conflicts += std::format(" and {} more", n - kNamed);
    }
    return out;
}

// What to merge, by the name a person knows and as the one commit it was when looked up: a fetch
// may move a ref at any moment, and what was checked is what must be merged.
struct Step {
    std::string name;
    std::string id;
};

std::expected<Step, Error>
step_of(const fs::path& tree, const std::string& name, const RunCommand& run) {
    auto id = git_ok(run, tree, {"rev-parse", "--verify", name + "^{commit}"});
    if (!id) {
        return std::unexpected(id.error());
    }
    return Step{.name = name, .id = std::string{trim(*id)}};
}

// Why `step`, on the way to `base`, must not be merged into `tree` as it is now.
std::expected<void, Error> may_merge(const fs::path& tree,
                                     std::string_view base,
                                     const Step& step,
                                     const std::string& merged,
                                     const RunCommand& run) {
    auto dirty = git_ok(run, tree, {"status", "--porcelain", "--untracked-files=no"});
    if (!dirty) {
        return std::unexpected(dirty.error());
    }
    if (!trim(*dirty).empty()) {
        return std::unexpected(Error{
            .exit = Exit::stopped,
            .message =
                std::format("{} has uncommitted changes: {} not merged in", tree.string(), base),
            .fix = "commit them, then merge the base"});
    }
    // In the middle of a rebase or a bisect: the merge would become a part of the one, and be on no
    // branch once the other ends.
    auto branch = git_ok(run, tree, {"branch", "--show-current"});
    if (!branch) {
        return std::unexpected(branch.error());
    }
    if (trim(*branch).empty()) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("{} not merged into {}: it is on no branch (a rebase or a "
                                         "bisect is open there?)",
                                         base,
                                         tree.string()),
                  .fix = "finish it, then merge the base"});
    }
    if (merge_head(tree, run)) {
        return std::unexpected(Error{
            .exit = Exit::stopped,
            .message = std::format(
                "{} not merged into {}: a merge of its own is open there", base, tree.string()),
            .fix = "commit or abort it, then merge the base"});
    }
    // git overwrites an ignored file with one the base starts to track: an `.env` would be lost.
    auto clash = ignored_overwritten(tree, merged, run);
    if (!clash) {
        return std::unexpected(clash.error());
    }
    if (const std::optional<std::string>& lost = *clash; lost.has_value()) {
        const auto& path = lost.value();
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("{} has an ignored {} where {} now tracks a file: not "
                                         "merged in",
                                         tree.string(),
                                         path,
                                         base),
                  .fix = std::format("move {} aside, then merge {}", path, step.name)});
    }
    return {};
}

} // namespace

std::expected<Restacked, Error> restack_worktree(const fs::path& tree,
                                                 std::string_view base,
                                                 const MergedPr& merged,
                                                 const RunCommand& run) {
    const auto& head = merged.head;
    auto at = git_ok(run, tree, {"rev-parse", "HEAD"});
    if (!at) {
        return std::unexpected(at.error());
    }
    const auto tip = std::string{trim(*at)};
    if (tip.starts_with(head) || !have_commit(tree, head, run)) {
        return Restacked::not_stacked; // the merged branch itself, or a head nobody has any more
    }
    auto on_head = is_ancestor(run, tree, head, "HEAD");
    if (!on_head) {
        return std::unexpected(on_head.error());
    }
    std::string incoming{base};
    const auto remote = git(run, tree, {"remote", "get-url", "origin"});
    const bool fetches = remote && remote->exit == 0;
    if (fetches) {
        incoming = std::format("refs/remotes/origin/{}", base);
    }
    if (!*on_head) {
        auto behind = is_ancestor(run, tree, "HEAD", head);
        if (!behind) {
            return std::unexpected(behind.error());
        }
        if (*behind) {
            return Restacked::not_stacked; // the merged branch, its later commits made elsewhere
        }
        // As far as the base is known here: no fetch for a branch that shares nothing with it.
        auto stacked = shares_own_commit(tree, incoming, merged, run);
        if (!stacked) {
            return std::unexpected(stacked.error());
        }
        if (!*stacked) {
            return Restacked::not_stacked;
        }
    }
    if (fetches) {
        // Into an explicit tracking ref: a single-branch clone fetches `main` without one.
        if (auto fetched = git_ok(
                run,
                tree,
                {"fetch", "--quiet", "origin", std::format("+refs/heads/{}:{}", base, incoming)});
            !fetched) {
            return std::unexpected(fetched.error());
        }
        if (!*on_head) { // a base commit newer than the ref was is the base's after all
            auto stacked = shares_own_commit(tree, incoming, merged, run);
            if (!stacked) {
                return std::unexpected(stacked.error());
            }
            if (!*stacked) {
                return Restacked::not_stacked;
            }
        }
    }
    if (*on_head) {
        auto followed = came_with_base(tree, incoming, head, run);
        if (!followed) {
            return std::unexpected(followed.error());
        }
        if (*followed) {
            return Restacked::not_stacked;
        }
    }
    // Built on an earlier head: the PR's later commits first, as what they are. A squashed base
    // alone would show them as a change to lines this branch has too, a conflict nobody made.
    std::vector<std::string> names;
    if (!*on_head) {
        names.push_back(head);
    }
    names.push_back(incoming);
    std::vector<Step> steps;
    for (const auto& name : names) {
        auto step = step_of(tree, name, run);
        if (!step) {
            return std::unexpected(step.error());
        }
        steps.push_back(std::move(*step));
    }
    // A merge, never a rebase: the branch is pushed and its PR open, and a rewrite would need a
    // force-push. After a squash merge both sides made the same change, which git merges cleanly.
    for (const auto& step : steps) {
        const auto stands = &step == &steps.front()
                                ? std::string{"left as it was"}
                                : std::format("only {} is merged in", steps.front().name);
        const auto then = step.name == incoming ? "" : std::format(", then {}", incoming);
        const auto fix =
            std::format("git -C {} merge {}{}", shell_word(tree.string()), step.name, then);
        const auto ahead = look_ahead(tree, step.id, run);
        if (!ahead) {
            return std::unexpected(Error{
                .exit = Exit::stopped,
                .message = std::format("{} not merged into {}: this git cannot tell beforehand "
                                       "what that would overwrite (2.38 and newer can): {}",
                                       step.name,
                                       tree.string(),
                                       stands),
                .fix = fix});
        }
        if (!ahead->conflicts.empty()) {
            return std::unexpected(Error{.exit = Exit::stopped,
                                         .message = std::format("{} conflicts with {}{}: {}",
                                                                tree.string(),
                                                                step.name,
                                                                ahead->conflicts,
                                                                stands),
                                         .fix = fix});
        }
        // Looked at right before this merge, in the tree it runs in: the one before changed that.
        if (auto may = may_merge(tree, base, step, ahead->merged, run); !may) {
            return std::unexpected(may.error());
        }
        // By its id, and the history names the branch, in git's own words: a commit-msg hook that
        // wants conventional commits lets those pass.
        constexpr std::string_view kRemotes = "refs/remotes/";
        const auto name = std::string_view{step.name};
        const auto message = std::format(
            "Merge branch '{}'", name.substr(name.starts_with(kRemotes) ? kRemotes.size() : 0));
        auto done = git(run, tree, {"merge", "--no-edit", "--quiet", "-m", message, step.id});
        if (!done) {
            return std::unexpected(done.error());
        }
        if (done->exit == 0) {
            continue;
        }
        // Never aborted, and never back over a step that merged: what somebody resolved, staged or
        // committed here by now would go with it.
        if (merge_head(tree, run) == step.id) {
            return std::unexpected(Error{
                .exit = Exit::stopped,
                .message = std::format("the merge of {} into {} did not finish and is open there",
                                       step.name,
                                       tree.string()),
                .fix = "resolve and commit it there" + then});
        }
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("git could not merge {} into {}: {} ({})",
                                         step.name,
                                         tree.string(),
                                         worktrees::tail(trim(done->err.shown())),
                                         stands),
                  .fix = fix});
    }
    return Restacked::merged;
}

} // namespace lol::app
