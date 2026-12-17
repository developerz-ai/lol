#pragma once

// The hygiene guards (docs/idea/09-hygiene.md): the only brakes lol has. Each one redirects (tells
// the model the right move) instead of asking a human. Pure functions over the command text, a
// path or a diff, so the table in 09 is a table test. Always on; no setting turns them off.

#include "lol/guards/user_work.hpp"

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
    std::filesystem::path scratch{};     // tmp/lol, wherever it is
    const UserWork* user_work = nullptr; // null: nobody recorded it, so nothing is refused for it
};

// Where a refused command is told to move what must not be lost: the weekly sweep of the scratch
// dir leaves it alone.
inline constexpr std::string_view kKeptDir = "kept";

// bash, before it runs: worktree placement, git stash, force-push to the default branch, poll
// loops (`while …; do sleep N; done`, `watch`), and what would lose the user's uncommitted work.
[[nodiscard]] Verdict inspect_command(std::string_view command, const Where& where);

// Does the command create a commit, and from what? The bash tool then scans that diff first.
enum class CommitScope : std::uint8_t {
    none,   // no `git commit`
    staged, // `git commit …`: the index
    all,    // `git commit -a/--all …`: index + tracked changes
};
[[nodiscard]] CommitScope commit_scope(std::string_view command);

// A git command that changes only the index, as it is replayed on a copy of it.
struct IndexCommand {
    std::filesystem::path dir{};
    std::vector<std::string> args{}; // after `git`
};

// The commit a bash call would make, decided before it runs: the index as it is, after the call's
// own index commands. A call where something before the commit may write files is refused with the
// calls to run instead: what it would commit does not exist yet.
struct CommitPlan {
    CommitScope scope = CommitScope::none;
    std::filesystem::path dir{};         // where it commits: the cwd after `cd <dir>` and `git -C`
    std::vector<IndexCommand> staging{}; // in order, before the commit
    std::string refusal{};               // non-empty: refused, saying exactly how to run it instead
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

// Text about to leave the machine (a PR body, a thread reply, a commit message): a secret shape,
// a home directory (/home/<user>/, /Users/<user>/) or an agent scratch path refuses it, naming the
// line and what was found (never a secret's value). Public repos keep what they get forever.
[[nodiscard]] std::optional<std::string> scan_public_text(std::string_view text);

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
    std::string text{}; // the line itself, trimmed: which test, which rule
};

[[nodiscard]] std::vector<Loosening> loosened(std::string_view unified_diff);

// 09 § Invisible to git: appends `tmp/lol/` and `.claude/worktrees/` to <git dir>/info/exclude
// when missing (repo-local, never committed). Idempotent; a worktree's .git file is followed.
[[nodiscard]] std::expected<void, std::string>
ensure_git_excludes(const std::filesystem::path& repo_root);

// Changes whenever HEAD of the checkout around `dir` moves: a commit, a checkout, a pull. Cheap
// (the size of its reflog, HEAD and its branch's loose ref; no process); empty outside a checkout.
[[nodiscard]] std::string head_stamp(std::filesystem::path dir);

} // namespace lol::guards
