#pragma once

// The hygiene guards (docs/idea/09-hygiene.md): the only brakes lol has. Each one redirects (tells
// the model the right move) instead of asking a human. Pure functions over the command text, a
// path or a diff, so the table in 09 is a table test. Always on; no setting turns them off.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace lol::guards {

struct Allow {};

struct Redirect {
    std::string message{}; // what was refused and the exact right move
};

using Verdict = std::variant<Allow, Redirect>;

[[nodiscard]] inline bool allowed(const Verdict& v) noexcept {
    return std::holds_alternative<Allow>(v);
}

struct Where {
    std::filesystem::path repo_root{}; // empty outside a git repo
    std::filesystem::path cwd{};
};

// bash, before it runs: worktree placement, git stash, force-push to the default branch, poll
// loops (`while …; do sleep N; done`, `watch`).
[[nodiscard]] Verdict inspect_command(std::string_view command, const Where& where);

// Does the command create a commit, and from what? The bash tool then scans that diff first.
enum class CommitScope : std::uint8_t {
    none,   // no `git commit`
    staged, // `git commit …`: the index
    all,    // `git commit -a/--all …`: index + tracked changes
};
[[nodiscard]] CommitScope commit_scope(std::string_view command);

// The commit a command would make, as far as it can be known before it runs.
struct CommitPlan {
    CommitScope scope = CommitScope::none;
    std::filesystem::path dir{}; // the repository it commits in (cwd, after `cd` and `git -C`)
    std::string unknown{};       // non-empty: why that repository cannot be known beforehand
    // Non-empty when the same call stages before committing, so the index scanned now is not the
    // one committed: the two halves, re-quoted, to run as separate calls.
    std::string stage_part{};
    std::string commit_part{};
};

[[nodiscard]] CommitPlan commit_plan(std::string_view command, const std::filesystem::path& cwd);

struct SecretHit {
    std::string file{};
    std::uint64_t line = 0; // line in the new file, 0 when unknown
    std::string kind{};     // "OpenAI-style key", "PEM private key", ".env file", …
};

// Secret shapes in the added lines of a unified diff, plus added `.env` files. Never includes the
// matched value itself (it would leak into the transcript).
[[nodiscard]] std::vector<SecretHit> scan_diff(std::string_view unified_diff);
// Refuses a commit whose diff has hits, naming file:line and the .gitignore fix.
[[nodiscard]] Verdict check_commit_diff(std::string_view unified_diff);

// write: a scratch-looking file at the repo root goes to tmp/lol/ instead.
struct WriteRedirect {
    std::filesystem::path path{}; // where it is written instead
    std::string note{};           // told to the model
};

[[nodiscard]] std::optional<WriteRedirect> redirect_write(const std::filesystem::path& target,
                                                          const Where& where);

// Allowed, but reported as "gate loosened" in the final report: a diff that disables a lint rule,
// adds skip/only/xfail, or lowers a coverage floor.
struct Loosening {
    std::string file{};
    std::uint64_t line = 0;
    std::string what{};
};

[[nodiscard]] std::vector<Loosening> loosened(std::string_view unified_diff);

// 09 § Invisible to git: appends `tmp/lol/` and `.claude/worktrees/` to <git dir>/info/exclude
// when missing (repo-local, never committed). Idempotent; a worktree's .git file is followed.
[[nodiscard]] std::expected<void, std::string>
ensure_git_excludes(const std::filesystem::path& repo_root);

} // namespace lol::guards
