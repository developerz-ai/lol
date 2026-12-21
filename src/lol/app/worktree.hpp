#pragma once

#include "lol/agent/subagents.hpp"
#include "lol/app/command.hpp"
#include "lol/app/error.hpp"
#include "lol/app/secret_env.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/process.hpp"

#include <boost/asio/any_io_executor.hpp>

#include <array>
#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
}

namespace lol::app {

// `lol -w <name>` (06-worktrees-and-queues.md): one place for a second branch in flight.
struct Worktree {
    std::filesystem::path path;                    // <repo>/.claude/worktrees/<name>
    std::string branch;                            // lol/<name>
    bool created = false;                          // false: an existing worktree was reused
    std::vector<std::filesystem::path> copied_env; // gitignored .env* files copied in
    std::optional<std::string> setup;              // the setup command run, if CLAUDE.md names one
};

// A name is a single path segment of [A-Za-z0-9._-], not starting with '.' or '-', ≤ 64 chars, and
// holds no key: it becomes the branch `lol/<name>`, published when it is pushed. The refusal never
// quotes one. `keys` knows the configured keys; without it, only the shapes keys come in.
[[nodiscard]] std::expected<void, Error> check_worktree_name(std::string_view name);
[[nodiscard]] std::expected<void, Error> check_worktree_name(std::string_view name,
                                                             const config::Scrubber& keys);

// What lol keeps in a repo and git must never see (09-hygiene.md § Invisible to git).
inline constexpr std::array<std::string_view, 2> kLolState{"tmp/lol/", ".claude/worktrees/"};

// First use in a repo: adds each kLolState entry that no line already covers to
// .git/info/exclude (repo-local, never committed), keeping the lines there. True when it wrote;
// false when everything was covered or `root` is not in a git repository (nothing is written).
[[nodiscard]] std::expected<bool, Error> exclude_lol_state(const std::filesystem::path& root,
                                                           const RunCommand& run);

struct SetupCommand {
    std::string line;
    std::string shell; // "bash" in a ```bash fence, else "sh"
};

// The setup command named in a CLAUDE.md "Commands" block: the first command line whose
// command is a setup script (`bin/setup`, `./setup`, `script/setup`, `make setup`, …) or whose
// trailing `# comment` begins with setup, install or bootstrap. nullopt when none.
[[nodiscard]] std::optional<SetupCommand> setup_command(std::string_view claude_md);

// Creates (or reuses) the worktree for `name` in the repo at `repo_root`: `git worktree add
// .claude/worktrees/<name> -b lol/<name>` (or onto the existing lol/<name> branch), keeps
// `.claude/worktrees/` out of `git status` via .git/info/exclude, copies the main checkout's
// gitignored top-level `.env*` files that the worktree lacks (each made ignored in the
// worktree first, never copied where git would show it), then runs the setup command when
// CLAUDE.md names one, until it has succeeded once. A failed setup is an error: a worktree
// without its deps fails its first gate for the wrong reason. An existing checkout is reused
// only when it is a worktree of this repo on lol/<name>. `run` is git's; `setup` runs only the
// project's setup line: an install or a first build, so the caller gives it kSetupTimeout and a
// heavy slot, never git's short limit.
[[nodiscard]] std::expected<Worktree, Error> ensure_worktree(const std::filesystem::path& repo_root,
                                                             std::string_view name,
                                                             const RunCommand& run,
                                                             const RunCommand& setup);

// The shared flock of the worktree at `dir` that marks it live: a prune never moves one while it is
// held (it takes the exclusive lock first). nullopt when `dir` was moved away before the lock
// took, or is gone: make it again (ensure_worktree) and hold that. Held until the fd closes.
[[nodiscard]] std::optional<tools::UniqueFd> hold_live(const std::filesystem::path& dir);

// What a `lol -w` run leaves behind, for its last line: the checkout the user looks at shows none
// of it. `.claude/worktrees/tags on lol/tags: 3 files not committed, 2 commits not in origin/main`;
// nullopt when all of it is merged. Asks git: never on an I/O thread.
[[nodiscard]] std::optional<std::string> work_left(const std::filesystem::path& tree,
                                                   const RunCommand& run);

// ---- pruning (07-storage.md § worktrees) -------------------------------------------------------

// What a pruned worktree may hold, ignored. Let go only on evidence that a build or a run makes it
// again (an output its build tree's .ninja_log lists, one of CMake's or Ninja's own files at that
// tree's root, lol's scratch `tmp/lol/` outside `tmp/lol/kept/`). Never let go, the worktree
// stays where it is: an `.env*` anywhere (but the top-level copy lol -w made, same bytes as the
// main checkout's) and `tmp/lol/kept/`, and anything else with no such evidence: the worktree
// stays where it is, never trashed, never deleted, and the report names the file. Nothing is
// copied anywhere.

// How long a pruned worktree stays in `.claude/worktrees/.trash/` before it is removed.
inline constexpr std::chrono::hours kTrashFor{std::chrono::hours{24 * 7}};

struct PruneOptions {
    // What "merged" is checked against: `origin/main`. Empty: the remote's HEAD (`origin/HEAD`);
    // without one nothing counts as merged, and nothing is pruned.
    std::string base{};
    // Heads of the PRs the forge says merged (full or ≥7-char shas): a squash merge leaves the
    // branch's commits off the base, yet its content is there.
    std::set<std::string, std::less<>> merged_heads{};
    // A live session lock holds this worktree (a `lol -w` window): it is kept.
    std::function<bool(const std::filesystem::path&)> in_use{};
    std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
};

struct PruneReport {
    std::vector<std::filesystem::path> quarantined; // moved to .claude/worktrees/.trash/
    std::vector<std::filesystem::path> removed;     // out of the trash after kTrashFor, branch too
    std::vector<std::pair<std::filesystem::path, std::string>> kept; // with why
};

// Moves every worktree under `<repo_root>/.claude/worktrees/` that is safe to lose to the trash,
// and removes what has been in the trash for kTrashFor, after the same checks pass again. Safe =
// all of: on a branch whose head is merged (reachable from the base, so every commit is on the
// remote, or the head of a PR the forge merged), no commit made on no branch, no live session lock
// and no process seen working inside it, and `git status --porcelain --ignored` showing nothing
// ignored but build products. A `.env` that is byte for byte the main checkout's (the copy
// `lol -w` made) may go too. A dirty, unmerged or unpushed worktree is never touched: it is
// reported and left. The removal deletes only files proven, each as it goes, to be git's or a
// build's with nobody writing to them (worktree_remove.hpp); one that stops leaves the worktree
// whole in the trash, and one a kill cut short is taken up by the next prune.
[[nodiscard]] std::expected<PruneReport, Error> prune_worktrees(
    const std::filesystem::path& repo_root, const PruneOptions& options, const RunCommand& run);

// A worktree a worker opened and left as it found it: on its own lol/<name>, no commit of its own,
// nothing changed, untracked or ignored that no build makes again, nobody inside it, no live hold.
// Removed with its branch, so unused worktrees never pile up under the cap: nothing can be lost.
// Why it stays otherwise.
[[nodiscard]] std::expected<void, std::string> discard_unused(const std::filesystem::path& tree,
                                                              const RunCommand& run);

// ---- stacked branches --------------------------------------------------------------------------

enum class Restacked { not_stacked, merged };

using MergedPr = agent::Worktrees::MergedPr;

// `merged` landed on `base`: when `tree`'s branch is stacked on its head, or on an earlier one, the
// base (the remote's `origin/<base>` after a fetch, else the local branch) is merged into it, so
// its PR shows only its own change; on an earlier head, what the PR got since is merged first. A
// merge, never a rebase: the branch is pushed, and a rewrite would need a force-push. A conflict
// leaves the tree as it was, and the error names the files; a tree with uncommitted changes is left
// alone.
[[nodiscard]] std::expected<Restacked, Error> restack_worktree(const std::filesystem::path& tree,
                                                               std::string_view base,
                                                               const MergedPr& merged,
                                                               const RunCommand& run);

// agent::Worktrees over git: the hive's `task {worktree}` and its restacks. The blocking git work
// runs on `blocking`, never on an agent's strand.
class GitWorktrees final : public agent::Worktrees {
public:
    // `heavy`: the queue a worktree's setup waits in (none: it runs at once). `secrets`: the env
    // names a setup never gets, as they are when it starts; it outlives this.
    GitWorktrees(std::filesystem::path repo_root,
                 RunCommand run,
                 boost::asio::any_io_executor blocking,
                 tools::HeavyGate* heavy = nullptr,
                 const SecretEnv* secrets = nullptr)
        : repo_root_(std::move(repo_root))
        , run_(std::move(run))
        , blocking_(std::move(blocking))
        , heavy_(heavy)
        , secrets_(secrets) {}

    // Git work runs on the blocking pool; the setup as an async child behind the heavy queue.
    // The lease's hold is a shared flock on the worktree's directory: pruning keeps it while held.
    boost::asio::awaitable<std::expected<Lease, std::string>> open(std::string name) override;
    boost::asio::awaitable<std::expected<std::string, std::string>>
    restack(std::filesystem::path tree, std::string base, MergedPr merged) override;
    boost::asio::awaitable<std::expected<void, std::string>>
    discard(std::filesystem::path tree) override;

private:
    [[nodiscard]] tools::ChildEnv setup_env() const;

    std::filesystem::path repo_root_;
    RunCommand run_;
    boost::asio::any_io_executor blocking_;
    tools::HeavyGate* heavy_;
    const SecretEnv* secrets_;
};

// A worktree's setup: an install or a first build may take long, and is killed only past this.
inline constexpr std::chrono::milliseconds kSetupTimeout{std::chrono::minutes{30}};
inline constexpr std::size_t kSetupOutput = std::size_t{64} * 1024;

} // namespace lol::app
