#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lol::agent {

// A roster line lists at most this many globs of one agent; past it they are summed up by
// directory (an agent's thousands of paths stay one short line).
inline constexpr std::size_t kRosterGlobs = 8;
// The whole roster line; past it the remaining agents are counted.
inline constexpr std::size_t kRosterBytes = 4096;

// Who may write which paths while a hive runs: the file set is the lock (docs/idea/05). Sets may
// partly meet: the earliest live claim that matches a path owns it. Paths nobody claimed belong to
// the coordinator, `main`. A claim in the checkout never reaches into a worktree.
class Ownership {
public:
    explicit Ownership(std::filesystem::path root) : root_(std::move(root)) {}

    // Claims `globs` for `agent`, less what others hold already: the answer names that
    // (`docs/a.md stays with worker:ui`), empty when nothing is. Fails, naming the holder, when a
    // glob would get nothing, or not the path it names; and for one with more `{a,b}` alternatives
    // than are expanded (split it). Decided by the globs alone, in memory, and granted when in
    // doubt: each write asks again. The set the agent holds, claimed again, keeps its place in
    // time.
    [[nodiscard]] std::expected<std::string, std::string> claim(std::string agent,
                                                                std::vector<std::string> globs);
    // What it held goes to the next live claim that matches.
    void release(std::string_view agent);

    // Would a claim of `globs` have `path`, relative to the root? Whoever holds what now.
    [[nodiscard]] bool covers(const std::vector<std::string>& globs, std::string_view path) const;

    // The agent holding `path` (absolute or relative to the root); nullopt = unclaimed.
    [[nodiscard]] std::optional<std::string> owner_of(const std::filesystem::path& path) const;

    // May `agent` write `path`? main may write anything unclaimed; a subagent only what it owns
    // (no claim = nowhere). Claims match anchored at the root.
    // The error is the tool result: `<path> is owned by <agent>, report the collision instead:
    // send {"to": "<agent>", "text": "need <path> changed: <the change>"}`.
    [[nodiscard]] std::expected<void, std::string>
    check_write(std::string_view agent, const std::filesystem::path& path) const;

    // check_write() for a write about to happen (the edit tools' may_write): an allowed one is
    // remembered, so an audit can tell whose edit changed a file.
    [[nodiscard]] std::expected<void, std::string> authorize(std::string_view agent,
                                                             const std::filesystem::path& path);
    // After the tool returned: the fingerprint (entry_fingerprint) `agent`'s allowed write left at
    // `path`. An audit gives the file to that agent only while it still has these bytes.
    void
    landed(std::string_view agent, const std::filesystem::path& path, std::uint64_t fingerprint);

    struct LastWrite {
        std::string agent;
        std::optional<std::uint64_t> landed{}; // nullopt: the write's result is not known
    };

    // The last write of `path` through an edit tool after the `since`-th allowed write
    // (writes()); nullopt = no edit tool wrote it since (a command did, if anything).
    [[nodiscard]] std::optional<LastWrite> last_write(const std::filesystem::path& path,
                                                      std::uint64_t since = 0) const;
    // The files whose last write since then was another agent's than `agent`, repo-relative, with
    // the fingerprint it left; not one whose result is not known.
    [[nodiscard]] std::map<std::string, std::uint64_t> left_by_others(std::string_view agent,
                                                                      std::uint64_t since) const;
    // How many writes authorize() has allowed so far: a run's audit starts counting here.
    [[nodiscard]] std::uint64_t writes() const;

    // `name: globs` for each live claim except `except`, for a brief's roster line.
    [[nodiscard]] std::string roster(std::string_view except) const;

    // Repo-relative, `/`-separated.
    [[nodiscard]] std::string relative(const std::filesystem::path& path) const;

    [[nodiscard]] const std::filesystem::path& root() const { return root_; }

private:
    // One claimed path or glob, and the directories it holds with all that is below.
    struct Glob {
        std::string text;
        std::vector<std::string> whole;

        bool operator==(const Glob&) const = default;
    };

    struct Claim {
        std::uint64_t seq = 0; // the order in time: the lowest that matches a path owns it
        std::vector<Glob> globs;
    };

    // The same, to be found by a path: views into claims_.
    struct Held {
        std::string_view glob;
        std::string_view holder;
        std::string_view dir; // what it matches is this, or below it
        std::uint64_t seq = 0;
    };

    // A claim as it is compared: its names told from its wildcards, and its literal directory part
    // resolved through symlinked directories like relative().
    [[nodiscard]] std::string resolve_claim(std::string_view given) const;
    // A segment that is there as it is spelled is a name: `app/{id}/**`.
    [[nodiscard]] std::string with_names(std::string_view glob) const;
    [[nodiscard]] std::optional<std::string> owner_locked(std::string_view path) const;
    [[nodiscard]] std::expected<void, std::string> allowed_locked(std::string_view agent,
                                                                  std::string_view rel) const;
    // A claim of another agent, made before the `seq`-th, that has the path `spelled` names, or all
    // a brace-free glob can match; nullopt = there is something to get.
    [[nodiscard]] std::optional<Held>
    taken_locked(std::string_view agent, std::uint64_t seq, std::string_view spelled) const;
    // What of `globs` stays with others, in words.
    [[nodiscard]] std::string
    shared_locked(std::string_view agent, std::uint64_t seq, const std::vector<Glob>& globs) const;
    void index_locked();

    std::filesystem::path root_;
    mutable std::mutex mu_;
    std::map<std::string, Claim, std::less<>> claims_; // agent → its claim
    std::uint64_t claimed_ = 0;                        // the last claim's seq
    // An agent may hold thousands of paths, and each write asks. Rebuilt when claims_ changes.
    std::vector<Held> paths_; // without a wildcard, sorted
    std::vector<Held> dirs_;  // the directories that globs hold whole (`dir`), sorted
    std::vector<Held> globs_; // with a wildcard, the earliest claim's first: tried in turn

    struct Write {
        std::string agent;
        std::uint64_t seq = 0;
        std::optional<std::uint64_t> landed{};
    };

    std::unordered_map<std::string, Write> writers_; // rel path → the last edit's
    std::uint64_t writes_ = 0;
};

} // namespace lol::agent
