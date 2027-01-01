#pragma once

#include "lol/os/fd.hpp"
#include "lol/proc/spawn.hpp"

#include <sys/types.h>
#include <termios.h>

#include <chrono>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace lol::app {

// The kill -9 half of "zero leftovers" (16 § FS and process essentials): a tiny child process
// that holds the read end of a pipe from lol. lol tells it every process group it starts
// (`watch`) and every group that is gone (`unwatch`). When the pipe closes — lol exited, or was
// killed with SIGKILL — the guard sends SIGTERM to each group still listed and to the others of
// its session (`timeout` makes one), SIGKILL after `grace`, and exits. PDEATHSIG only reaches
// direct children; a group reaches what bash put in the background too. Destroying the guard closes
// the pipe and reaps it. Signals do not end it (`pkill lol` reaches it too), only the EOF. When lol
// started on a terminal and its mode is still one of lol's at the EOF, the guard puts the settings
// back: a kill -9 leaves no terminal without echo. And it deletes the session's scratchpad
// (`remove_at_exit`) when lol could not: a SIGTERM to the REPL, a kill -9.
class ProcessGuard {
public:
    // `terminal`: fd 0's settings before any raw mode, put back at the EOF; nullopt: fd 0's as
    // they are now, when it is a terminal.
    [[nodiscard]] static std::expected<ProcessGuard, std::string>
    start(std::chrono::milliseconds grace = std::chrono::seconds{1},
          std::optional<termios> terminal = std::nullopt);

    ProcessGuard(ProcessGuard&& other) noexcept;
    ProcessGuard& operator=(ProcessGuard&&) = delete;
    ProcessGuard(const ProcessGuard&) = delete;
    ProcessGuard& operator=(const ProcessGuard&) = delete;
    ~ProcessGuard();

    // Thread-safe. An error means the guard is gone; the group is still recorded in lol.db for
    // the next start to reap.
    [[nodiscard]] std::expected<void, std::string> watch(pid_t pgid);
    [[nodiscard]] std::expected<void, std::string> unwatch(pid_t pgid);

    // Thread-safe. The directory the guard deletes at the EOF, after it stops the groups
    // (config::remove_dir): `dir_fd` is lol's own fd on it, whose device and inode go with the
    // path, so the guard opens and keeps the path only while it is that directory; one moved or
    // put in its place, before or after, is never touched. An empty path: none (lol deleted it
    // itself). A path with a newline, or too long for one atomic pipe write, is refused.
    [[nodiscard]] std::expected<void, std::string> remove_at_exit(const std::filesystem::path& dir,
                                                                  int dir_fd = -1);

    [[nodiscard]] pid_t pid() const { return pid_; }

private:
    ProcessGuard(pid_t pid, os::Fd pipe) : pid_(pid), pipe_(std::move(pipe)) {}

    [[nodiscard]] std::expected<void, std::string> send(char op, pid_t pgid);
    [[nodiscard]] std::expected<void, std::string> write_line(const std::string& msg);

    pid_t pid_;
    os::Fd pipe_; // its write end
    std::mutex mutex_;
};

// Tells `guard` of a program's group; without one, nobody. A guard that is gone is logged: the
// program runs all the same.
[[nodiscard]] proc::GroupWatch guard_watch(ProcessGuard* guard);

} // namespace lol::app
