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

// Who may write which paths while a hive runs: the file set is the lock (docs/idea/05). Paths
// nobody claimed belong to the coordinator, `main`.
class Ownership {
public:
    explicit Ownership(std::filesystem::path root) : root_(std::move(root)) {}

    // Claims `globs` for `agent`. Fails, naming the holder, when a glob overlaps a live claim, and
    // refuses a glob with more `{a,b}` alternatives than are expanded (split it): every overlap is
    // decided exactly, by the globs alone, in memory.
    [[nodiscard]] std::expected<void, std::string> claim(std::string agent,
                                                         std::vector<std::string> globs);
    void release(std::string_view agent);

    // The agent holding `path` (absolute or relative to the root); nullopt = unclaimed.
    [[nodiscard]] std::optional<std::string> owner_of(const std::filesystem::path& path) const;

    // May `agent` write `path`? main may write anything unclaimed; a subagent only inside its
    // own claim (none = nowhere). Claims match anchored at the root, as they overlap-check.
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
    // last_write()'s agent.
    [[nodiscard]] std::optional<std::string> last_writer(const std::filesystem::path& path,
                                                         std::uint64_t since = 0) const;
    // How many writes authorize() has allowed so far: a run's audit starts counting here.
    [[nodiscard]] std::uint64_t writes() const;

    // `name: globs` for each live claim except `except`, for a brief's roster line.
    [[nodiscard]] std::string roster(std::string_view except) const;

    // Repo-relative, `/`-separated.
    [[nodiscard]] std::string relative(const std::filesystem::path& path) const;

    [[nodiscard]] const std::filesystem::path& root() const { return root_; }

private:
    // A claim's literal directory part, resolved through symlinked directories like relative().
    [[nodiscard]] std::string resolve_claim(std::string_view glob) const;
    // Do two claims share a path?
    [[nodiscard]] static bool overlaps(std::string_view a, std::string_view b);
    [[nodiscard]] std::optional<std::string> owner_locked(std::string_view rel) const;
    [[nodiscard]] std::expected<void, std::string> allowed_locked(std::string_view agent,
                                                                  std::string_view rel) const;

    // One claimed path or glob, and who holds it: views into claims_.
    struct Held {
        std::string_view glob;
        std::string_view holder;
    };

    // The claims `at` or a directory it is in names, in paths_.
    template <typename Visit>
    bool any_above_locked(std::string_view at, Visit&& visit) const;
    // Another agent's claim that shares a path with `glob`; nullopt = it is free for `agent`.
    [[nodiscard]] std::optional<Held> met_locked(std::string_view agent,
                                                 std::string_view glob) const;
    void index_locked();

    std::filesystem::path root_;
    mutable std::mutex mu_;
    std::map<std::string, std::vector<std::string>, std::less<>> claims_; // agent → its globs
    // The same, to be found by a path: an agent may hold thousands, and each write asks. Rebuilt
    // when claims_ changes.
    std::vector<Held> paths_; // without a wildcard, sorted
    std::vector<Held> globs_; // with one: tried in turn

    struct Write {
        std::string agent;
        std::uint64_t seq = 0;
        std::optional<std::uint64_t> landed{};
    };

    std::unordered_map<std::string, Write> writers_; // rel path → the last edit's
    std::uint64_t writes_ = 0;
};

} // namespace lol::agent
