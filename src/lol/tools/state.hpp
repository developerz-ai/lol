#pragma once

// Per-agent-run state the tools share: the file-state map (stale-read guard), the todo list, the
// done-when items and the reminders channel.

#include "lol/tools/fs.hpp"
#include "lol/tools/lru.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

// Things lol learns between steps (a task finished, a file changed on disk). Thread-safe:
// background tasks push from any thread; the agent drains at the next tool result (contracts § 3
// Reminders).
class Reminders {
public:
    void push(std::string text);
    [[nodiscard]] std::vector<std::string> drain();
    [[nodiscard]] bool empty() const;
    // Called after every push, outside the lock (the agent's wake-up).
    void on_push(std::function<void()> waker);
    // Drains and renders "\n<lol-reminder>…</lol-reminder>" per entry; empty when nothing pending.
    [[nodiscard]] std::string drain_block();

    // Work that will push here when it ends (a background command, a `pr` wait) holds this until
    // it has pushed. Letting go calls the waker too, so whoever waits looks again.
    // `ends`: it ends by itself (a `pr` wait); a command may be a server.
    [[nodiscard]] static std::shared_ptr<void> expect(std::shared_ptr<Reminders> self, bool ends);

    // What a merge started on its base branch: beside a turn it counts as a command does, and the
    // end of a run waits for it, until then at most. From then on it counts as let go, and nobody
    // is called: whoever waits looks again at that time.
    struct Merged {
        std::string what; // in words for the user who waits with it
        std::chrono::steady_clock::time_point until;
    };

    [[nodiscard]] static std::shared_ptr<void> expect_merged(std::shared_ptr<Reminders> self,
                                                             Merged merged);
    // Every expect() from now on is numbered from here.
    [[nodiscard]] std::uint64_t mark() const;
    // How many of those numbered `since` or later are still held: of what ends by itself, or all.
    enum class Work : std::uint8_t { that_ends, merged, any };
    [[nodiscard]] std::size_t expected(std::uint64_t since, Work work) const;
    // The newest expect_merged() of those; empty when none is held.
    [[nodiscard]] std::optional<Merged> merged(std::uint64_t since) const;
    // Was there one, whatever became of it?
    [[nodiscard]] bool had_merged(std::uint64_t since) const;

private:
    struct Expected {
        Work work = Work::any; // any: a command, which may never end
        Merged merged{.what = {}, .until = std::chrono::steady_clock::time_point::max()};
    };

    [[nodiscard]] static std::shared_ptr<void> hold(std::shared_ptr<Reminders> self, Expected why);
    void release(std::uint64_t number);

    mutable std::mutex mutex_;
    std::vector<std::string> pending_;
    std::map<std::uint64_t, Expected> expected_; // by number
    std::uint64_t next_ = 0;
    std::uint64_t merges_end_ = 0; // one past the number of the newest expect_merged()
    std::function<void()> waker_;
};

enum class FileOp : std::uint8_t { read, write };

// abs path → what this agent last saw (contracts § 3 file-state contract): the content hash, the
// stamp stat gave then, and whether a change on disk was already reported. An LRU: a record moves
// a path to the front, and past kMaxEntries the least recently recorded goes, which only makes that
// path "unread" again.
// Confined to its agent's strand (every tool call of an agent and the loop's step start run there):
// no lock, and work on the blocking pool gets a snapshot (seen_as) instead of the map.
class FileState {
public:
    // What the agent last saw of one path: a value, so work off the strand can judge with it.
    struct Seen {
        std::uint64_t hash = 0;
        FileOp op = FileOp::read;
        // The agent read these bytes, or wrote all of them. False once it edited a file it never
        // read, or one that had changed since: more edits are safe, replacing the file is not.
        bool whole = true;
    };

    static constexpr std::size_t kMaxEntries = 16384;
    // changed_on_disk stats this many paths, most recent first: a stat each per step.
    static constexpr std::size_t kWatched = 1024;

    // Stats the path itself for the stamp (the caller just read or wrote these bytes).
    void record(const std::filesystem::path& path, std::string_view content, FileOp op);
    void record(const std::filesystem::path& path,
                std::uint64_t hash,
                const std::optional<FileStamp>& stamp,
                FileOp op,
                bool whole = true);
    // The path is no longer "read" (a read whose page was never shown).
    void forget(const std::filesystem::path& path);
    [[nodiscard]] bool seen(const std::filesystem::path& path) const;
    [[nodiscard]] std::optional<Seen> seen_as(const std::filesystem::path& path) const;

    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

    // ok when the file on disk still has the content this agent last read or wrote.
    [[nodiscard]] std::expected<void, std::string>
    check_fresh(const std::filesystem::path& path) const;
    // Same, judged on bytes the caller already read (the exact bytes an edit is planned on), so
    // no second read can disagree with them.
    [[nodiscard]] std::expected<void, std::string> check_fresh(const std::filesystem::path& path,
                                                               std::string_view content) const;
    // Same, judged on the hash of those bytes (a mapped file hashed through its line index).
    [[nodiscard]] std::expected<void, std::string> check_fresh(const std::filesystem::path& path,
                                                               std::uint64_t hash) const;

    // A path whose bytes on disk are no longer what this agent last saw, reported once per change.
    struct Change {
        std::filesystem::path path;
        FileOp op = FileOp::read;
        bool deleted = false;
        std::optional<std::string> by{}; // the lol agent that wrote it, when known
    };

    // A path as last seen on disk: a snapshot for a scan off the strand.
    struct Probe {
        std::filesystem::path path;
        std::optional<FileStamp> stamp{};
        std::int64_t stamped_at = 0;
    };

    // What a scan found for one probe: its stamp moved (or was racy) and its bytes were hashed
    // (`now`), or the file is gone (nullopt). Probes stat said nothing about are not reported.
    struct Found {
        Probe probe;
        std::optional<Digest> now{};
    };

    // The most recent paths, newest first.
    [[nodiscard]] std::vector<Probe> probes(std::size_t most = kWatched) const;
    // Applies a scan's findings (on the strand). A path recorded again since its probe was taken
    // is skipped: the new record is newer than the scan. A change already returned is not
    // returned again until the bytes change once more.
    [[nodiscard]] std::vector<Change> absorb(std::span<const Found> found);
    // probes(), scan_disk() and absorb() in one go, on the calling thread.
    [[nodiscard]] std::vector<Change> changed_on_disk();

private:
    struct Entry {
        std::uint64_t hash = 0;
        FileOp op = FileOp::read;
        std::optional<FileStamp> stamp{}; // as last seen on disk (by the record or a check)
        std::int64_t stamped_at = 0;      // when, for racy()
        bool whole = true;                // Seen::whole
        bool reported = false;            // the change to reported_hash (or the delete) was said
        std::uint64_t reported_hash = 0;
    };

    Lru<Entry> entries_{kMaxEntries};
};

enum class TodoStatus : std::uint8_t { pending, in_progress, done, dropped };

struct TodoItem {
    std::string text{};
    TodoStatus status = TodoStatus::pending;
    std::string pr{};                 // the title of the PR it belongs to; empty: none
    std::string why{};                // why it was dropped
    std::vector<std::string> needs{}; // PR titles or item texts that must be done first
    bool left_out = false;            // dropped because a call no longer named it, not for a reason

    bool operator==(const TodoItem&) const = default;
};

struct AgentState {
    FileState files{};
    std::vector<TodoItem> todo{};
    std::shared_ptr<Reminders> reminders = std::make_shared<Reminders>();
    // The agent's name ("main", a subagent's), set by the loop: a change this agent writes is
    // attributed to it in the other agents' reminders.
    std::string name{};
    // Bumped by the agent loop at each user (or judge) message: per-turn guards key on it.
    std::uint64_t turn = 0;
    // Where bash left the shell (`cd` persists); empty until a command has moved it.
    std::filesystem::path cwd{};

    // Per-turn counters of this agent (the MCP gateway's loop guards), cleared when turn moves on.
    struct TurnCounts {
        std::uint64_t turn = 0;
        std::map<std::string, int, std::less<>> seen{};
    };

    TurnCounts turn_counts{};

    // The paths the root-clutter guard sent to scratch: asked for again, they are meant.
    std::set<std::filesystem::path> redirected{};
};

// The disk side of a scan: each probe stat'ed, and hashed only when its stamp moved or is racy.
// Pure, for the blocking pool; it stops early (reporting what it found) when asked to.
[[nodiscard]] std::vector<FileState::Found> scan_disk(std::span<const FileState::Probe> probes,
                                                      const std::stop_token& stop);

// Before each step: every file this agent read or wrote recently is stat'ed, and hashed again only
// when its size or mtime moved. Each path whose bytes changed since is pushed to the agent's
// reminders once, naming who changed it when that is known. The awaitable form scans on
// `blocking` (the pool) and records and pushes back on the caller's executor (the agent's strand):
// what the toolbox's begin_step runs. The plain form does it all on the calling thread.
[[nodiscard]] boost::asio::awaitable<void> note_disk_changes(AgentState& agent,
                                                             boost::asio::any_io_executor blocking);
void note_disk_changes(AgentState& agent);

// ok when `hash_now` (the bytes on disk) is what `seen` recorded; else the "changed on disk since
// you read it (by …)" error. Pure but for the process-wide writer lookup: safe off the strand.
[[nodiscard]] std::expected<void, std::string>
fresh(const std::filesystem::path& path, const FileState::Seen& seen, std::uint64_t hash_now);

// The last write a lol agent of this process made to a path, so a change another agent sees on
// disk can say who made it. Process-wide and bounded; a later write by anyone else (a stamp that
// no longer matches) unnames it.
void note_writer(const std::filesystem::path& path, std::string_view agent, const FileStamp& stamp);
[[nodiscard]] std::optional<std::string> writer_of(const std::filesystem::path& path,
                                                   const FileStamp& now);

// A write this agent made, recorded on its strand: its file state now holds the new bytes, and
// other agents that see the change are told this agent made it. `whole`: FileState::Seen::whole.
void record_write(AgentState& agent,
                  const std::filesystem::path& path,
                  const Written& written,
                  bool whole = true);

// XXH64 (seed 0), streamed: content identity for the stale-read guard, the line index and stable
// ids. Word-at-a-time, about 20 times the byte-wise FNV it replaced, with no dependency.
class Hasher {
public:
    void update(std::string_view bytes) noexcept;
    [[nodiscard]] std::uint64_t digest() const noexcept;

private:
    std::uint64_t v_[4] = {0x60EA27EEADC0B5D6ULL, 0xC2B2AE3D27D4EB4FULL, 0, 0x61C8864E7A143579ULL};
    unsigned char buf_[32] = {};
    std::size_t buffered_ = 0;
    std::uint64_t total_ = 0;
};

[[nodiscard]] std::uint64_t hash_bytes(std::string_view bytes) noexcept;

} // namespace lol::tools
