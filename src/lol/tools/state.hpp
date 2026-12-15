#pragma once

// Per-agent-run state the tools share: the file-state map (stale-read guard), the todo list, the
// done-when items and the reminders channel.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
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
    // Called after every push, outside the lock (the agent's wake-up).
    void on_push(std::function<void()> waker);
    // Drains and renders "\n<lol-reminder>…</lol-reminder>" per entry; empty when nothing pending.
    [[nodiscard]] std::string drain_block();

private:
    std::mutex mutex_;
    std::vector<std::string> pending_;
    std::function<void()> waker_;
};

enum class FileOp : std::uint8_t { read, write };

// abs path → what this agent last saw (contracts § 3 file-state contract). Bounded: the oldest
// entries go first past kMaxEntries, which only makes an old path "unread" again.
class FileState {
public:
    static constexpr std::size_t kMaxEntries = 4096;

    void record(const std::filesystem::path& path, std::string_view content, FileOp op);
    [[nodiscard]] bool seen(const std::filesystem::path& path) const;
    // ok when the file on disk still has the content this agent last read or wrote.
    [[nodiscard]] std::expected<void, std::string>
    check_fresh(const std::filesystem::path& path) const;
    // Same, judged on bytes the caller already read (the exact bytes an edit is planned on), so
    // no second read can disagree with them.
    [[nodiscard]] std::expected<void, std::string> check_fresh(const std::filesystem::path& path,
                                                               std::string_view content) const;
    void forget(const std::filesystem::path& path);

private:
    struct Entry {
        std::uint64_t hash = 0;
        std::uint64_t seq = 0;
        FileOp op = FileOp::read;
    };

    std::map<std::filesystem::path, Entry> entries_;
    std::uint64_t seq_ = 0;
};

enum class TodoStatus : std::uint8_t { pending, in_progress, done };

struct TodoItem {
    std::string text{};
    TodoStatus status = TodoStatus::pending;
};

struct AgentState {
    std::string name = "main";
    FileState files{};
    std::vector<TodoItem> todo{};
    std::vector<std::string> done_when{};
    std::shared_ptr<Reminders> reminders = std::make_shared<Reminders>();
    // Bumped by the agent loop at each user (or judge) message: per-turn guards key on it.
    std::uint64_t turn = 0;

    // Per-turn counters of this agent (the MCP gateway's loop guards), cleared when turn moves on.
    struct TurnCounts {
        std::uint64_t turn = 0;
        std::map<std::string, int, std::less<>> seen{};
    };

    TurnCounts turn_counts{};
};

// 64-bit FNV-1a: content identity for the stale-read guard and the edit line index.
[[nodiscard]] std::uint64_t hash_bytes(std::string_view bytes) noexcept;

} // namespace lol::tools
