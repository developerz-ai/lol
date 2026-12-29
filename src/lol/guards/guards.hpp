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
#include <span>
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
    // What it loses that nobody asked for and git has no copy of, though it is no uncommitted work:
    // an `.env`, the repository itself. Copied as well.
    std::vector<std::string> unasked{};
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
    const config::Scrubber* known = nullptr; // configured keys: secrets in public text too

    // As text: comparing paths part by part is slow, and a long line compares very many.
    friend bool operator==(const Where& a, const Where& b) {
        return a.cwd.native() == b.cwd.native() && a.repo_root.native() == b.repo_root.native() &&
               a.scratch.native() == b.scratch.native() && a.user_work == b.user_work &&
               a.background == b.background && a.known == b.known;
    }
};

// Where a refused command is told to move what must not be lost: the weekly sweep of the scratch
// dir leaves it alone.
inline constexpr std::string_view kKeptDir = "kept";

// bash, before it runs: worktree placement, git stash, force-push to the default branch, poll
// loops (`while …; do sleep N; done`, `watch`), and what would lose the user's uncommitted work.
[[nodiscard]] Verdict inspect_command(std::string_view command, const Where& where);

// Copies what `allow` names into <scratch>/kept/ (a name already there gets a `.1`, `.2` … suffix),
// so the loss can still be undone by hand. The line to tell the model, or why not.
[[nodiscard]] std::expected<std::string, std::string> keep_copies(const Allow& allow,
                                                                  const Where& where);

// The words of each simple command in `command`, from its command word on (keywords, env
// assignments and the time/sudo/exec/command/nohup/env wrappers skipped), quotes removed;
// here-document bodies are data, not commands. What a classifier of commands looks at.
[[nodiscard]] std::vector<std::vector<std::string>> command_words(std::string_view command);

// Does `command` end inside a here-document without its last line? What is put behind it would be
// text of that one, and no command.
[[nodiscard]] bool ends_in_heredoc(std::string_view command);

// Where a bash call runs `git commit` or `git push`. No key gets into git unseen, whatever stands
// before them on the line (an edit, a build, a `git add` that may not run): the shell itself stops
// there and asks lol, which reads what is staged, or what a push would send, and says go or not
// (tools/git_stop.hpp).
struct GitStops {
    // The words that call them, sorted: `git`, `timeout`, `xargs`. Empty: the call runs none.
    std::vector<std::string> programs{};
    bool in_shells = false; // one stands in a `bash -c`: that shell must stop, too
    std::string refusal{};  // non-empty: refused, saying what to run instead
};

[[nodiscard]] GitStops git_stops(std::string_view command, const config::Scrubber* known = nullptr);

enum class CommitScope : std::uint8_t {
    none,   // no `git commit`
    staged, // `git commit …`: the index
    all,    // `git commit -a/--all …`, or with paths: index + tracked changes
};

// One such command as it is about to run, by its words, which the shell has expanded.
struct GitAsk {
    std::vector<std::string> git{}; // `git` and its own options: `git -C sub`; empty: neither
    std::vector<std::string> env{}; // set for it alone: `env GIT_DIR=x git push`
    std::string unseen{};           // why lol cannot tell where it runs: `env -C x git commit`
    CommitScope scope = CommitScope::none;
    std::string message{};                      // of a commit: its -m texts
    std::vector<std::filesystem::path> files{}; // and what -F names
    bool reads_input = false;                   // -F -
    std::vector<std::string> revs{};            // what a push sends; empty: no commit
    std::vector<std::string> has{};             // and the revisions that are there already
    std::string refusal{};                      // of a push: it rewrites the default branch
};

// What `git config -z --get-regexp` is asked for a push: what it sends, and where, stands there.
inline constexpr std::string_view kPushConfig =
    R"(^(push\.default|remote\..*|branch\..*\.(merge|remote|pushremote)|url\..*\.pushinsteadof)$)";

// And `git for-each-ref`, of the branches and of each remote's HEAD, for rows of the same kind: the
// branch it runs on, as `HEAD`, and what those stand for.
inline constexpr std::string_view kPushRefs =
    "--format=%00%(if)%(HEAD)%(then)HEAD%0a%(refname)%(else)%(refname)%0a%(symref)%(end)%00";

// `push_config`: what they answered. A push is judged with it, not before.
[[nodiscard]] GitAsk read_git(std::span<const std::string> words,
                              const std::filesystem::path& cwd,
                              std::string_view push_config = {});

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
// checked whole. A longer line (a minified bundle, a notebook's image) is checked in parts that
// overlap by kOverlap, more than any key is long.
class SecretScanner {
public:
    explicit SecretScanner(const config::Scrubber* known = nullptr);
    SecretScanner(const SecretScanner&) = delete;
    SecretScanner& operator=(const SecretScanner&) = delete;
    SecretScanner(SecretScanner&&) = delete;
    SecretScanner& operator=(SecretScanner&&) = delete;
    ~SecretScanner();

    static constexpr std::size_t kMaxLine = 1024UZ * 1024;
    static constexpr std::size_t kOverlap = 4096;

    void feed(std::string_view chunk); // any slicing
    [[nodiscard]] std::vector<SecretHit> finish() &&;

private:
    void check_part();
    void end_line();

    class Impl;
    std::unique_ptr<Impl> impl_;
    std::string partial_;   // the line not ended yet; of a long one, what is not checked
    bool overlong_ = false; // inside a line past kMaxLine
    char marker_ = ' ';     // that line's first character (+, -, space)
};

// A file that holds a machine's secrets by its name: `.env`, `.env.local`; not `.env.example`.
[[nodiscard]] bool env_file(std::string_view path);

// Refuses a commit whose diff has hits, naming file:line and the .gitignore fix.
[[nodiscard]] Verdict secrets_verdict(const std::vector<SecretHit>& hits);

// The same for a push of commits that are made already. `way_back`: how to get at them, up to the
// advice.
[[nodiscard]] std::string secrets_pushed(const std::vector<SecretHit>& hits,
                                         std::string_view way_back);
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
// adds skip/only/xfail, lowers a coverage floor, or changes what an existing test expects.
struct Loosening {
    std::string file{};
    std::uint64_t line = 0;
    std::string what{};
    std::string text{}; // the line itself, trimmed: which test, which rule
};

// Ends the `what` of a skip that stands in a test the same diff adds to a file that was there:
// nothing checked before is off.
inline constexpr std::string_view kInNewTest = ", in a new test";

[[nodiscard]] std::vector<Loosening> loosened(std::string_view unified_diff);

// A coverage floor that a diff moves, up or down: `fail_under` 80 → 90. Unset: there was none under
// that key where the new one stands, or none is left where the old one stood.
struct FloorMove {
    std::string file{};
    std::string key{};
    std::uint64_t line = 0;
    std::optional<double> was{};
    std::optional<double> now{};

    bool operator==(const FloorMove&) const = default;
};

// The tests a diff brings into test files, by name, in order; one that only moved is none.
[[nodiscard]] std::vector<std::string> tests_added(std::string_view unified_diff);

// loosened over a diff that comes in pieces, whole lines with their file's header before them (a
// hunk at a time, say): an assertion one hunk takes out may stand in the next.
class LooseningScanner {
public:
    LooseningScanner();
    ~LooseningScanner();
    LooseningScanner(LooseningScanner&&) noexcept;
    LooseningScanner& operator=(LooseningScanner&&) noexcept;
    LooseningScanner(const LooseningScanner&) = delete;
    LooseningScanner& operator=(const LooseningScanner&) = delete;

    void feed(std::string_view piece);
    // What the pieces held; the next piece starts a new diff.
    [[nodiscard]] std::vector<Loosening> finish();
    // The coverage floors those pieces moved: of the diff finish() ended, until the next piece.
    [[nodiscard]] std::vector<FloorMove> floors() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// Changes whenever HEAD of the checkout around `dir` moves: a commit, a checkout, a pull. Cheap
// (the size of its reflog, HEAD and its branch's loose ref; no process); empty outside a checkout.
[[nodiscard]] std::string head_stamp(std::filesystem::path dir);

} // namespace lol::guards
