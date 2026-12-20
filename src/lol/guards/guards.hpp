#pragma once

// The hygiene guards (docs/idea/09-hygiene.md): the only brakes lol has. Each one redirects (tells
// the model the right move) instead of asking a human. Pure functions over the command text, a
// path or a diff, so the table in 09 is a table test. Always on; no setting turns them off.

#include "lol/guards/user_work.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::guards {

struct Allow {
    // Files of the user's that the command loses, as the user's own words asked: the bash tool
    // copies them to <scratch>/kept/ (keep_copies) before it runs. Relative to UserWork::root.
    std::vector<std::string> keep{};
};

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
    bool background = false;             // the command runs as a background task
};

// Where a refused command is told to move what must not be lost: the weekly sweep of the scratch
// dir leaves it alone.
inline constexpr std::string_view kKeptDir = "kept";

// bash, before it runs: worktree placement, git stash, force-push to the default branch, poll
// loops (`while …; do sleep N; done`, `watch`), and what would lose the user's uncommitted work.
[[nodiscard]] Verdict inspect_command(std::string_view command, const Where& where);

// Copies Allow::keep into <scratch>/kept/ (a name already there gets a `.1`, `.2` … suffix), so a
// loss the user asked for can still be undone by hand. The line to tell the model, or why not.
[[nodiscard]] std::expected<std::string, std::string> keep_copies(const Allow& allow,
                                                                  const Where& where);

// The words of each simple command in `command`, from its command word on (keywords, env
// assignments and the time/sudo/exec/command/nohup/env wrappers skipped), quotes removed;
// here-document bodies are data, not commands. What a classifier of commands looks at.
[[nodiscard]] std::vector<std::vector<std::string>> command_words(std::string_view command);

// Does the command create a commit, and from what? The bash tool then scans that diff first.
enum class CommitScope : std::uint8_t {
    none,   // no `git commit`
    staged, // `git commit …`: the index
    all,    // `git commit -a/--all …`: index + tracked changes
};
[[nodiscard]] CommitScope commit_scope(std::string_view command);

// The commit a bash call would make, decided before it runs. A commit must run alone in its call
// (after `cd <dir>` at most): then nothing else in the call can change what it commits, and the
// diff scanned before it runs is exactly the candidate. Anything else is refused with the calls to
// run instead.
struct CommitPlan {
    CommitScope scope = CommitScope::none;
    std::filesystem::path dir{}; // where it commits: the cwd after `cd <dir>` and `git -C`
    std::string refusal{};       // non-empty: refused, saying exactly how to run it instead
};

[[nodiscard]] CommitPlan commit_plan(std::string_view command, const std::filesystem::path& cwd);

struct SecretHit {
    std::string file{};
    std::uint64_t line = 0; // line in the new file, 0 when unknown
    std::string kind{};     // "OpenAI-style key", "PEM private key", ".env file", …
};

// Secret shapes (config::kKeyShapes, PEM private keys with a body) in the added lines of a unified
// diff, a configured key of `known`'s anywhere in them, plus newly added `.env` files. Never
// includes the matched value itself (it would leak into the transcript).
[[nodiscard]] std::vector<SecretHit> scan_diff(std::string_view unified_diff,
                                               const config::Scrubber* known = nullptr);

// scan_diff over a diff that arrives in pieces (a `git diff` read as it streams): it holds one line
// at a time (at most kMaxLine bytes) and the hits, never the diff, so a commit of any size is
// checked whole. An added line longer than kMaxLine cannot be checked: it is a hit of its own,
// never a silent pass.
class SecretScanner {
public:
    explicit SecretScanner(const config::Scrubber* known = nullptr);
    SecretScanner(const SecretScanner&) = delete;
    SecretScanner& operator=(const SecretScanner&) = delete;
    SecretScanner(SecretScanner&&) = delete;
    SecretScanner& operator=(SecretScanner&&) = delete;
    ~SecretScanner();

    static constexpr std::size_t kMaxLine = 1024UZ * 1024;

    void feed(std::string_view chunk); // any slicing
    [[nodiscard]] std::vector<SecretHit> finish() &&;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
    std::string partial_;   // the line not ended yet
    bool overlong_ = false; // inside a line past kMaxLine: skipped to its newline
    char marker_ = ' ';     // that line's first character (+, -, space)
};

// Refuses a commit whose diff has hits, naming file:line and the .gitignore fix.
[[nodiscard]] Verdict secrets_verdict(const std::vector<SecretHit>& hits);
[[nodiscard]] Verdict check_commit_diff(std::string_view unified_diff);

// Text about to leave the machine (a PR body, a thread reply, a commit message): a secret shape,
// a configured key of `known`'s, a home directory (/home/<user>/, /Users/<user>/; not a URL's
// route) or an agent scratch path refuses it, naming the line and what was found (never a secret's
// value). Public repos keep what they get forever.
[[nodiscard]] std::optional<std::string> scan_public_text(std::string_view text,
                                                          const config::Scrubber* known = nullptr);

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

// Changes whenever HEAD of the checkout around `dir` moves: a commit, a checkout, a pull. Cheap
// (the size of its reflog, HEAD and its branch's loose ref; no process); empty outside a checkout.
[[nodiscard]] std::string head_stamp(std::filesystem::path dir);

} // namespace lol::guards
