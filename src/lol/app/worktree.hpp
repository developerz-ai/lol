#pragma once

#include "lol/agent/subagents.hpp"
#include "lol/app/command.hpp"
#include "lol/app/error.hpp"
#include "lol/app/secret_env.hpp"
#include "lol/config/env.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/process.hpp"

#include <sys/types.h>
#include <unistd.h>

#include <boost/asio/any_io_executor.hpp>

#include <array>
#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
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

// A name is a single path segment of [A-Za-z0-9._-], not starting with '.' or '-', not ending in
// '.', ≤ 64 chars, not `trash` (its branches are lol/trash/<secs>-<name>), and holds no key: it
// becomes the branch `lol/<name>`, published when it is pushed. The refusal never quotes one.
// `keys` knows the configured keys; without it, only the shapes keys come in.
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

// git's own command to let it work in the checkout at `root`, when it refuses that one as another
// user's (a checkout mounted into a container). It is asked only where `root` or its .git is not
// `me`'s: this runs on every start, before the first request.
[[nodiscard]] std::optional<std::string>
let_git_in(const std::filesystem::path& root, const RunCommand& run, uid_t me = ::geteuid());

struct SetupCommand {
    std::string line;
    std::string shell; // "bash" in a ```bash fence, else "sh"
};

// The setup command that a CLAUDE.md or AGENTS.md names, the first that is plainly one; nullopt
// when none is. docs/guide/sessions.md § The setup command has the forms:
//   - a list line that begins with the word, then one command: "- Setup: `npm ci`";
//   - in a block for a shell (`sh`, `bash`, `shell`, `zsh` or no tag) under a heading with
//     "command", "setup" or "install" a line whose command is a setup script (`bin/setup`,
//     `make setup`, …) or whose trailing `# comment` begins with setup, install or bootstrap;
//   - the only line of the first such block under the heading "Setup".
// It is run, and one that fails keeps `lol -w` from opening: what only stands where a command could
// (a config file, output, a prompt, a file's name) is none.
[[nodiscard]] std::optional<SetupCommand> setup_command(std::string_view rules);

// Creates (or reuses) the worktree for `name` in the repo at `repo_root`: `git worktree add
// .claude/worktrees/<name> -b lol/<name>` (or onto the existing lol/<name> branch), keeps
// `.claude/worktrees/` out of `git status` via .git/info/exclude, copies the main checkout's
// gitignored top-level `.env*` files that the worktree lacks (each made ignored in the
// worktree first, never copied where git would show it), then runs the setup command when
// CLAUDE.md, or else AGENTS.md, names one, until it has succeeded once. A failed setup is an error:
// a worktree without its deps fails its first gate for the wrong reason; so is a submodule that
// could not be checked out, and the next open gets what is missing. An existing checkout is reused
// only when it is a worktree of this repo on lol/<name>. One that git was killed in the middle of
// checking out, or a submodule in it, is made anew when all in it is in its commit too, else
// refused. `run` is git's; `setup` runs only the project's setup line: an install or a first build,
// so the caller gives it kSetupTimeout and a heavy slot, never git's short limit. `known`: the keys
// that stay out of what is told of one that failed; null: the key shapes alone. `checkout` runs the
// one git that writes all the files: minutes in a large repository, so it gets kSetupTimeout too.
// Empty: `run` does.
[[nodiscard]] std::expected<Worktree, Error>
ensure_worktree(const std::filesystem::path& repo_root,
                std::string_view name,
                const RunCommand& run,
                const RunCommand& setup,
                const config::Scrubber* known = nullptr,
                const RunCommand& checkout = {});

// The shared flock of the worktree at `dir` that marks it live: a prune never moves one while it is
// held (it takes the exclusive lock first). nullopt when `dir` was moved away before the lock
// took, or is gone: make it again (ensure_worktree) and hold that. Held until the fd closes.
[[nodiscard]] std::optional<tools::UniqueFd> hold_live(const std::filesystem::path& dir);

// What a `lol -w` run leaves behind, for its last line: the checkout the user looks at shows none
// of it. `.claude/worktrees/tags on lol/tags: 3 files not committed, 2 commits not in origin/main`;
// nullopt when it holds no change and its commits landed on the base, squashed or not, as of the
// last fetch. Asks git: never on an I/O thread.
[[nodiscard]] std::optional<std::string> work_left(const std::filesystem::path& tree,
                                                   const RunCommand& run);

// ---- pruning (07-storage.md § worktrees) -------------------------------------------------------

// What a merged worktree may hold, ignored, and still go to the trash: only what a build or a run
// makes again, on evidence (an output its build tree's .ninja_log lists and that is no newer than
// it, one of CMake's or Ninja's own files at that tree's root, a file an installer put there, lol's
// scratch `tmp/lol/` outside `tmp/lol/kept/`), and the top-level `.env*` lol -w copied in, same
// bytes as the main checkout's. With anything else in it, the worktree stays where it is: the
// report names the file. Nothing is copied anywhere.

struct PruneOptions {
    // What "merged" is checked against: `origin/main`. Empty: the remote's HEAD (`origin/HEAD`),
    // else its main or master; without any nothing counts as merged, and nothing is pruned.
    std::string base{};
    // A live session lock holds this worktree (a `lol -w` window): it is kept.
    std::function<bool(const std::filesystem::path&)> in_use{};
    // Ends the emptying of the trash between two files: the next prune goes on with it.
    std::stop_token stop{};
    // A worktree is emptied once it has been in the trash for a day.
    std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
    // Where Bun keeps its cache.
    config::EnvLookup env = config::process_env();
};

struct PruneReport {
    std::vector<std::filesystem::path> quarantined; // moved to .claude/worktrees/.trash/
    std::vector<std::filesystem::path> emptied;     // in the trash for a day: now gone
    std::vector<std::pair<std::filesystem::path, std::string>> kept; // with why
};

// Moves every worktree under `<repo_root>/.claude/worktrees/` that is safe to lose to the trash.
// One that has been there for a day is emptied, file by file, of what is no only copy, and goes
// when nothing else was in it; what stays there is reported as kept, its files named. No branch is
// ever deleted. Safe = all of: on a branch whose head is merged (reachable from the base, or its
// patch is there, squashed or rebased), no commit made on no branch, no
// live session lock and no process seen working inside it, and `git status --porcelain --ignored`
// showing nothing ignored but build products. A `.env` that is byte for byte the main checkout's
// (the copy `lol -w` made) may go too. A dirty, unmerged or unpushed worktree is never touched: it
// is reported and left.
[[nodiscard]] std::expected<PruneReport, Error> prune_worktrees(
    const std::filesystem::path& repo_root, const PruneOptions& options, const RunCommand& run);

// ---- stacked branches --------------------------------------------------------------------------

enum class Restacked { not_stacked, merged };

using MergedPr = agent::Worktrees::MergedPr;

// `merged` landed on `base`: when `tree`'s branch is stacked on its head, or on an earlier one, the
// base (the remote's `origin/<base>` after a fetch, else the local branch) is merged into it, so
// its PR shows only its own change; on an earlier head, what the PR got since is merged first. A
// merge, never a rebase: the branch is pushed, and a rewrite would need a force-push. A merge
// that would conflict is not begun, one already made stays, and the error names the files. A tree
// with uncommitted changes, or a merge of its own open, is left alone.
[[nodiscard]] std::expected<Restacked, Error> restack_worktree(const std::filesystem::path& tree,
                                                               std::string_view base,
                                                               const MergedPr& merged,
                                                               const RunCommand& run);

// agent::Worktrees over git: the hive's `task {worktree}` and its restacks. The blocking git work
// runs on `blocking`, never on an agent's strand.
class GitWorktrees final : public agent::Worktrees {
public:
    // `heavy`: the queue a worktree's setup waits in (none: it runs at once). `secrets`: the env
    // names a setup never gets, as they are when it starts; it outlives this. `hooks`: told of the
    // process group of a setup or a submodule checkout, so that all it started ends with lol.
    // `scrubber`: the keys known now, for what is told of a setup that failed. `checkout`: as for
    // ensure_worktree().
    GitWorktrees(std::filesystem::path repo_root,
                 RunCommand run,
                 boost::asio::any_io_executor blocking,
                 tools::HeavyGate* heavy = nullptr,
                 const SecretEnv* secrets = nullptr,
                 tools::SpawnHooks hooks = {},
                 std::function<const config::Scrubber*()> scrubber = {},
                 RunCommand checkout = {})
        : repo_root_(std::move(repo_root))
        , run_(std::move(run))
        , blocking_(std::move(blocking))
        , heavy_(heavy)
        , secrets_(secrets)
        , hooks_(std::move(hooks))
        , scrubber_(std::move(scrubber))
        , checkout_(std::move(checkout)) {}

    // Git work runs on the blocking pool; the setup as an async child behind the heavy queue.
    // The lease's hold is a shared flock on the worktree's directory: pruning keeps it while held.
    boost::asio::awaitable<std::expected<Lease, std::string>> open(std::string name) override;
    boost::asio::awaitable<std::expected<std::string, std::string>>
    restack(std::filesystem::path tree, std::string base, MergedPr merged) override;

private:
    std::filesystem::path repo_root_;
    RunCommand run_;
    boost::asio::any_io_executor blocking_;
    tools::HeavyGate* heavy_;
    const SecretEnv* secrets_;
    tools::SpawnHooks hooks_;
    std::function<const config::Scrubber*()> scrubber_;
    RunCommand checkout_;
};

// A worktree's setup: an install or a first build may take long, and is killed only past this.
inline constexpr std::chrono::milliseconds kSetupTimeout{std::chrono::minutes{30}};
inline constexpr std::size_t kSetupOutput = std::size_t{64} * 1024;

} // namespace lol::app
