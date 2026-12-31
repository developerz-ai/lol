#pragma once

#include "lol/os/process.hpp"
#include "lol/store/clock.hpp"
#include "lol/store/paths.hpp"

#include <boost/asio/io_context.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::net {
class HttpsClient;
} // namespace lol::net

namespace lol::store {
class Db;
} // namespace lol::store

namespace lol::app {

// Process-wide settings every run needs before anything else (16-systems-tricks.md):
// SIGPIPE ignored (a closed peer is an error code, not a dead lol) and RLIMIT_NOFILE raised to
// the hard limit (many MCP servers + subagents + pooled sockets); a program lol starts still gets
// the one lol was started with. Idempotent.
void harden_process();

// The branch checked out in the checkout at `root`, read from its HEAD file: a git for it would
// hold every start. "" = detached. nullopt: only git can say (GIT_DIR is set, or the refs are no
// files).
[[nodiscard]] std::optional<std::string> head_branch(const std::filesystem::path& root);

// Start-of-session work that must never delay the prompt (16 § Startup and shutdown):
// pre-warm, MCP connects, catalog refresh, daily maintenance, update check. Each task runs on
// its own thread with a stop token; the destructor requests stop and joins every task, so
// shutdown order is: the owner of BackgroundTasks is destroyed after the turn is cancelled and
// before the DB writer flushes. A task's failure is reported once through `report` (a dim
// banner line in the REPL, the log otherwise), never thrown.
class BackgroundTasks {
public:
    using Report = std::function<void(std::string_view task, std::string_view error)>;
    // Returns "" when done or stopped, else the error. A stopped task returns "", not an error.
    using Task = std::function<std::string(std::stop_token)>;

    explicit BackgroundTasks(Report report);
    ~BackgroundTasks();
    BackgroundTasks(const BackgroundTasks&) = delete;
    BackgroundTasks& operator=(const BackgroundTasks&) = delete;
    BackgroundTasks(BackgroundTasks&&) = delete;
    BackgroundTasks& operator=(BackgroundTasks&&) = delete;

    void start(std::string name, Task task);

    // Runs `task` after `first` and then every `every` while the process lives (the 24 h
    // maintenance of a lol that runs for days); each failing round is reported. It has no end to
    // wait for, so join() stops it: a round in flight sees its token and stops at once.
    void start_periodic(std::string name,
                        std::chrono::milliseconds every,
                        Task task,
                        std::chrono::milliseconds first = {});

    // Waits for every task started with start() to finish (headless runs that want them done
    // before exit); stops the periodic ones first.
    void join();

private:
    struct Running {
        std::jthread thread;
        bool periodic = false;
    };

    Report report_;
    std::mutex mutex_;
    std::vector<Running> threads_;
};

// The daily maintenance as a task for start_periodic(): opens its own lol.db connection and runs
// store::Maintenance when this process wins the day's claim, then prune_merged_worktrees(). What
// walks directories does so on a thread of its own at low priority; what writes lol.db does not,
// since the session's own saves wait for that lock. Its stop token ends it between jobs and
// interrupts a VACUUM in flight (sqlite3_interrupt), so exit never waits for it (06 step 4).
// `scrubber`: CommandOwner::scrubber of the git it runs.
[[nodiscard]] BackgroundTasks::Task
maintenance_task(store::Paths paths,
                 store::Now now = store::system_now(),
                 std::function<const config::Scrubber*()> scrubber = {});

// In every repo lol has sessions in, moves the worktrees under .claude/worktrees/ that are merged
// and hold nothing of value to the trash, and empties what has been there for a day of all that is
// no only copy (prune_worktrees, app/worktree.hpp). A worktree a live session works in stays. The
// stop token ends the git calls, and the emptying between two files. The errors, as
// maintenance_task reports them; "" = none.
[[nodiscard]] std::string
prune_merged_worktrees(store::Db& db,
                       const store::Paths& paths,
                       const std::stop_token& stop,
                       std::function<const config::Scrubber*()> scrubber = {});

// Lowers the calling thread to SCHED_BATCH at nice 19 and the lowest best-effort I/O level: what
// else runs goes first, yet the thread is never starved. Best effort: false when the kernel
// refused.
bool run_at_low_priority();

inline constexpr int kLowestNice = 19;

// The pre-warm (16 § Startup): while the user types, resolve, connect and finish TLS to the
// default provider's host on `io`, so the first request reuses that connection. Owned by the run:
// the destructor cancels a warm still in flight. Failure is silent by design: the first request
// connects as it would have, and says why if it cannot.
class Prewarm {
public:
    // `since_boot`: the clock of again(); tests pass a fake.
    Prewarm(net::HttpsClient& client,
            boost::asio::io_context& io,
            std::string url,
            std::function<std::chrono::nanoseconds()> since_boot = os::since_boot);
    ~Prewarm();
    Prewarm(const Prewarm&) = delete;
    Prewarm& operator=(const Prewarm&) = delete;
    Prewarm(Prewarm&&) = delete;
    Prewarm& operator=(Prewarm&&) = delete;

    // The user types, and `url` is where the next request goes: /model may have changed it. Most
    // model APIs closed the connection of the start 15 s after it. Warms once more, unless one is
    // pooled, a warm is under way or, to the same url, opened one in the last 10 s or failed (no
    // network: the request will say so). Cheap enough for every key. Any thread.
    void again(std::string url);

    // Cancels a warm still in flight (the run ended); the destructor does it too. Any thread.
    void cancel();

    // Whether the warm has ended, and how: "" = a connection is pooled, else why not. Any thread.
    [[nodiscard]] bool ended() const;
    [[nodiscard]] std::string outcome() const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace lol::app
