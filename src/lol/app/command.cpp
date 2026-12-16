#include "lol/app/command.hpp"

#include "lol/app/guard.hpp"
#include "lol/app/log.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <format>
#include <optional>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

extern char** environ;

namespace lol::app {

namespace {

// What a command wrote just before it exited, through a filter it did not wait for.
constexpr std::chrono::milliseconds kLastOutput{200};

// When a run has to be over: at its timeout, or once a stop request and the owner's grace passed.
class Deadline {
public:
    Deadline(std::chrono::milliseconds timeout, const CommandOwner& owner)
        : at_(std::chrono::steady_clock::now() + timeout), stop_(owner.stop), grace_(owner.grace) {}

    // After a stop request, asks `group` to end and shortens the deadline; once.
    void enforce(pid_t group) {
        if (stopped_ || !stop_.stop_requested()) {
            return;
        }
        stopped_ = true;
        at_ = std::min(at_, std::chrono::steady_clock::now() + grace_);
        if (grace_.count() > 0) {
            (void)::kill(-group, SIGTERM); // ESRCH: it just ended, which is the goal
        }
    }

    [[nodiscard]] bool stopped() const { return stopped_; }

    [[nodiscard]] std::chrono::milliseconds left() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            at_ - std::chrono::steady_clock::now());
    }

private:
    std::chrono::steady_clock::time_point at_;
    std::stop_token stop_;
    std::chrono::milliseconds grace_;
    bool stopped_ = false;
};

// Owns one fd; closed on scope exit.
class Fd {
public:
    explicit Fd(int fd = -1) noexcept : fd_(fd) {}

    ~Fd() { reset(); }

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&&) = delete;
    Fd& operator=(Fd&&) = delete;

    [[nodiscard]] int get() const noexcept { return fd_; }

    void reset() noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_;
};

class SpawnActions {
public:
    SpawnActions() { ::posix_spawn_file_actions_init(&actions_); }

    ~SpawnActions() { ::posix_spawn_file_actions_destroy(&actions_); }

    SpawnActions(const SpawnActions&) = delete;
    SpawnActions& operator=(const SpawnActions&) = delete;
    SpawnActions(SpawnActions&&) = delete;
    SpawnActions& operator=(SpawnActions&&) = delete;

    [[nodiscard]] posix_spawn_file_actions_t* get() noexcept { return &actions_; }

private:
    posix_spawn_file_actions_t actions_{};
};

class SpawnAttr {
public:
    SpawnAttr() { ::posix_spawnattr_init(&attr_); }

    ~SpawnAttr() { ::posix_spawnattr_destroy(&attr_); }

    SpawnAttr(const SpawnAttr&) = delete;
    SpawnAttr& operator=(const SpawnAttr&) = delete;
    SpawnAttr(SpawnAttr&&) = delete;
    SpawnAttr& operator=(SpawnAttr&&) = delete;

    [[nodiscard]] posix_spawnattr_t* get() noexcept { return &attr_; }

private:
    posix_spawnattr_t attr_{};
};

std::string errno_text(std::string_view what, int err) {
    return std::format("{}: {}", what, std::generic_category().message(err));
}

// The child's environment: ours, plus the non-interactive settings (16 § Processes) so git
// never prompts for credentials or opens a pager.
std::vector<std::string> child_env() {
    constexpr std::array<std::string_view, 3> forced{
        "GIT_TERMINAL_PROMPT=0", "GIT_PAGER=cat", "PAGER=cat"};
    std::vector<std::string> env;
    for (char** e = environ; *e != nullptr; ++e) {
        const std::string_view entry{*e};
        bool overridden = false;
        for (const auto f : forced) {
            overridden = overridden || entry.starts_with(f.substr(0, f.find('=') + 1));
        }
        if (!overridden) {
            env.emplace_back(entry);
        }
    }
    env.insert(env.end(), forced.begin(), forced.end());
    return env;
}

// Keeps the first kOutputCap bytes of stdout and the last kErrorTail bytes of stderr.
void keep(CommandResult& result, bool is_out, std::string_view chunk) {
    if (is_out) {
        const auto room = kOutputCap - std::min(kOutputCap, result.out.size());
        result.out.append(chunk.substr(0, room));
        result.truncated = result.truncated || chunk.size() > room;
        return;
    }
    result.err.append(chunk);
    if (result.err.size() > kErrorTail) {
        result.err.erase(0, result.err.size() - kErrorTail);
        result.truncated = true;
    }
}

// Whether `pid` ended. It is not reaped: its pid, and so its group id, stays taken.
std::expected<bool, std::string> has_exited(pid_t pid) {
    siginfo_t info{};
    while (::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) != 0) {
        if (errno != EINTR) {
            return std::unexpected(errno_text("waitid", errno));
        }
    }
    return info.si_pid == pid;
}

// Reads both pipes to EOF, or until kLastOutput after `group`'s leader exited: a helper it left
// running (`server &`) may hold them for ever; after a stop, until the deadline. An error is a
// deadline or a stop request (""), or a failed poll (its text).
std::expected<void, std::string>
drain(int out_fd, int err_fd, pid_t group, Deadline& deadline, CommandResult& result) {
    std::array<char, 16384> buf{};
    std::array<pollfd, 2> fds{pollfd{.fd = out_fd, .events = POLLIN, .revents = 0},
                              pollfd{.fd = err_fd, .events = POLLIN, .revents = 0}};
    int open = 2;
    std::optional<std::chrono::steady_clock::time_point> last;
    while (open > 0) {
        deadline.enforce(group);
        if (!last) {
            const auto over = has_exited(group);
            if (!over) {
                return std::unexpected(over.error());
            }
            if (*over) {
                last = std::chrono::steady_clock::now() + kLastOutput;
            }
        } else if (!deadline.stopped() && std::chrono::steady_clock::now() >= *last) {
            return {}; // a stopped one has the grace to write its last words
        }
        const auto left = deadline.left();
        if (left.count() <= 0) {
            return std::unexpected(std::string{});
        }
        const auto wait = std::min(left, kStopPoll);
        if (::poll(fds.data(), fds.size(), static_cast<int>(wait.count())) < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(errno_text("poll", errno));
        }
        for (std::size_t i = 0; i < fds.size(); ++i) {
            if (fds[i].fd < 0 || fds[i].revents == 0) {
                continue;
            }
            const auto n = ::read(fds[i].fd, buf.data(), buf.size());
            if (n > 0) {
                keep(result, i == 0, std::string_view{buf.data(), static_cast<std::size_t>(n)});
            } else if (n == 0 || errno != EINTR) {
                fds[i].fd = -1;
                --open;
            }
        }
    }
    return {};
}

// Waits for `pid` to exit by `deadline`, without reaping it. False when it is still running then,
// or at a stop request.
std::expected<bool, std::string> exits_by(pid_t pid, Deadline& deadline) {
    // A child closes its output microseconds before it exits, and the first request waits for
    // several git calls: look again soon, then back off.
    constexpr auto kMaxPause = std::chrono::microseconds{10'000};
    auto pause = std::chrono::microseconds{50};
    for (;;) {
        if (auto over = has_exited(pid); !over || *over) {
            return over;
        }
        deadline.enforce(pid);
        if (deadline.left().count() <= 0) {
            return false;
        }
        std::this_thread::sleep_for(pause);
        pause = std::min(pause * 2, kMaxPause);
    }
}

} // namespace

std::expected<CommandResult, std::string> run_command(std::span<const std::string> argv,
                                                      const std::filesystem::path& cwd,
                                                      std::chrono::milliseconds timeout,
                                                      const CommandOwner& owner) {
    if (argv.empty()) {
        return std::unexpected(std::string{"run_command: empty argv"});
    }
    if (owner.stop.stop_requested()) {
        return std::unexpected(std::format("{} stopped", argv[0]));
    }
    std::array<int, 2> out_pipe{-1, -1};
    std::array<int, 2> err_pipe{-1, -1};
    if (::pipe2(out_pipe.data(), O_CLOEXEC) != 0) {
        return std::unexpected(errno_text("pipe", errno));
    }
    Fd out_read{out_pipe[0]};
    Fd out_write{out_pipe[1]};
    if (::pipe2(err_pipe.data(), O_CLOEXEC) != 0) {
        return std::unexpected(errno_text("pipe", errno));
    }
    Fd err_read{err_pipe[0]};
    Fd err_write{err_pipe[1]};

    SpawnActions actions;
    ::posix_spawn_file_actions_addopen(actions.get(), STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_adddup2(actions.get(), out_write.get(), STDOUT_FILENO);
    ::posix_spawn_file_actions_adddup2(actions.get(), err_write.get(), STDERR_FILENO);
    const auto dir = cwd.string();
    if (!dir.empty()) {
        ::posix_spawn_file_actions_addchdir_np(actions.get(), dir.c_str());
    }
    SpawnAttr attr;
    ::posix_spawnattr_setflags(attr.get(), POSIX_SPAWN_SETPGROUP);
    ::posix_spawnattr_setpgroup(attr.get(), 0);

    std::vector<std::string> args(argv.begin(), argv.end());
    std::vector<char*> c_argv;
    for (auto& a : args) {
        c_argv.push_back(a.data());
    }
    c_argv.push_back(nullptr);
    auto env = child_env();
    std::vector<char*> c_env;
    for (auto& e : env) {
        c_env.push_back(e.data());
    }
    c_env.push_back(nullptr);

    pid_t pid = -1;
    const int rc =
        ::posix_spawnp(&pid, c_argv[0], actions.get(), attr.get(), c_argv.data(), c_env.data());
    if (rc != 0) {
        return std::unexpected(errno_text(std::format("spawn {}", argv[0]), rc));
    }
    if (owner.guard != nullptr) {
        if (auto ok = owner.guard->watch(pid); !ok) {
            log::warn("guard: {}", ok.error());
        }
    }
    out_write.reset();
    err_write.reset();

    CommandResult result;
    Deadline deadline{timeout, owner};
    const auto drained = drain(out_read.get(), err_read.get(), pid, deadline, result);
    // The exit is bounded by the same deadline: a child that closed its output early (a setup
    // script logging to a file) still cannot outlive it.
    std::expected<bool, std::string> exited = false;
    if (drained) {
        exited = exits_by(pid, deadline);
    }
    // The child is its own group leader (POSIX_SPAWN_SETPGROUP, pgroup 0) and not reaped yet, so
    // the group is still ours: what it left running in the background ends with it, on success
    // too.
    ::kill(-pid, SIGKILL);
    if (owner.guard != nullptr) { // before the reap: after it the id may be another group's
        if (auto ok = owner.guard->unwatch(pid); !ok) {
            log::warn("guard: {}", ok.error());
        }
    }
    int raw = 0;
    while (::waitpid(pid, &raw, 0) < 0) {
        if (errno != EINTR) {
            return std::unexpected(errno_text("waitpid", errno));
        }
    }
    if (deadline.stopped() && owner.grace.count() > 0) {
        result.stopped = true;
        return result;
    }
    if (!drained && !drained.error().empty()) {
        return std::unexpected(drained.error());
    }
    if (!exited) {
        return std::unexpected(exited.error());
    }
    if (!*exited && owner.stop.stop_requested()) {
        return std::unexpected(std::format("{} stopped", argv[0]));
    }
    if (!*exited) {
        return std::unexpected(std::format("{} timed out after {}", argv[0], timeout));
    }
    result.exit = WIFEXITED(raw) ? WEXITSTATUS(raw) : -1;
    return result;
}

} // namespace lol::app
