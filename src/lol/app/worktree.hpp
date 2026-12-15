#pragma once

#include "lol/app/command.hpp"
#include "lol/app/error.hpp"

#include <array>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// `lol -w <name>` (06-worktrees-and-queues.md): one place for a second branch in flight.
struct Worktree {
    std::filesystem::path path;                    // <repo>/.claude/worktrees/<name>
    std::string branch;                            // lol/<name>
    bool created = false;                          // false: an existing worktree was reused
    std::vector<std::filesystem::path> copied_env; // gitignored .env* files copied in
    std::optional<std::string> setup;              // the setup command run, if CLAUDE.md names one
};

// A name is a single path segment of [A-Za-z0-9._-], not starting with '.' or '-', ≤ 64 chars.
[[nodiscard]] std::expected<void, Error> check_worktree_name(std::string_view name);

// What lol keeps in a repo and git must never see (09-hygiene.md § Invisible to git).
inline constexpr std::array<std::string_view, 2> kLolState{"tmp/lol/", ".claude/worktrees/"};

// First use in a repo: adds each kLolState entry that no line already covers to
// .git/info/exclude (repo-local, never committed), keeping the lines there. True when it wrote;
// false when everything was covered or `root` is not in a git repository (nothing is written).
[[nodiscard]] std::expected<bool, Error> exclude_lol_state(const std::filesystem::path& root,
                                                           const RunCommand& run);

// The setup command named in a CLAUDE.md "Commands" block: the first command line whose
// command is a setup script (`bin/setup`, `./setup`, `script/setup`, `make setup`, …) or whose
// trailing `# comment` says setup/install/bootstrap. nullopt when none.
[[nodiscard]] std::optional<std::string> setup_command(std::string_view claude_md);

// Creates (or reuses) the worktree for `name` in the repo at `repo_root`: `git worktree add
// .claude/worktrees/<name> -b lol/<name>` (or onto the existing lol/<name> branch), keeps
// `.claude/worktrees/` out of `git status` via .git/info/exclude, copies the main checkout's
// gitignored top-level `.env*` files that the worktree lacks (each made ignored in the
// worktree first, never copied where git would show it), then runs the setup command when
// CLAUDE.md names one, until it has succeeded once. A failed setup is an error: a worktree
// without its deps fails its first gate for the wrong reason. An existing checkout is reused
// only when it is a worktree of this repo on lol/<name>.
[[nodiscard]] std::expected<Worktree, Error> ensure_worktree(const std::filesystem::path& repo_root,
                                                             std::string_view name,
                                                             const RunCommand& run);

// A worktree whose work is merged.
struct Removable {
    std::filesystem::path path;
    std::string branch;
    // Shows what is only there now. Not a command that removes: the look is already old when the
    // user reads it, and `git worktree remove` deletes an ignored file edited since.
    std::string inspect;
};

// The `.claude/worktrees/*` that look safe to remove (07-storage.md § Auto maintenance): the branch
// has commits and the base branch holds them (as ancestors, or as a squash: merging the branch
// changes nothing), and nothing in the checkout is changed, untracked, or ignored and nowhere
// else. A deleted upstream alone is not proof. Only looks: no worktree, branch or file is
// touched, because a process still inside a checkout can save there at any moment.
[[nodiscard]] std::expected<std::vector<Removable>, Error>
removable_worktrees(const std::filesystem::path& repo_root, const RunCommand& run);

} // namespace lol::app
