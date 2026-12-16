#pragma once

#include <chrono>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace lol::app {

// Process-wide settings every run needs before anything else (16-systems-tricks.md):
// SIGPIPE ignored (a closed peer is an error code, not a dead lol) and RLIMIT_NOFILE raised to
// the hard limit (many MCP servers + subagents + pooled sockets). Idempotent.
void harden_process();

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

    // Waits for every task to finish (headless runs that want maintenance done before exit).
    void join();

private:
    Report report_;
    std::mutex mutex_;
    std::vector<std::jthread> threads_;
};

} // namespace lol::app
