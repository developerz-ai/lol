#include "lol/app/command.hpp"

#include "lol/app/guard.hpp"
#include "lol/app/secret_env.hpp"
#include "lol/config/scrub.hpp"
#include "lol/os/process.hpp"
#include "lol/proc/spawn.hpp"
#include "lol/tools/process.hpp"

#include <fcntl.h>
#include <poll.h>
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

// What a command that has to end gets to put away what it holds. Git takes its .lock files along
// when it is asked; killed, it leaves them, and the user's next commit fails on one.
constexpr std::chrono::milliseconds kPutAway{500};

// Everyone the command `leader` started: its group, and who made one of its own in its session, as
// `timeout` does.
void signal_all(pid_t leader, int signal) {
    (void)::kill(-leader, signal); // ESRCH: it just ended, which is the goal
    (void)os::signal_sessions({&leader, 1}, signal);
}

// Waits for all of them to end. The leader may be a shell, gone before the git it started.
void wait_for_all(pid_t leader, std::chrono::steady_clock::time_point until) {
    while (!os::session_of(leader).empty() && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(kStopPoll);
    }
}

// When a run has to be over: at its timeout, or once a stop request and the owner's grace passed.
class Deadline {
public:
    Deadline(std::chrono::milliseconds timeout, const CommandOwner& owner)
        : at_(std::chrono::steady_clock::now() + timeout), stop_(owner.stop), grace_(owner.grace) {}

    // After a stop request, asks all of `leader`'s to end and shortens the deadline; once.
    void enforce(pid_t leader) {
        if (stopped_ || !stop_.stop_requested()) {
            return;
        }
        stopped_ = true;
        at_ = std::min(at_, std::chrono::steady_clock::now() + grace_);
        if (grace_.count() > 0) {
            signal_all(leader, SIGTERM);
        }
    }

    [[nodiscard]] std::chrono::steady_clock::time_point at() const { return at_; }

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

std::string errno_text(std::string_view what, int err) {
    return std::format("{}: {}", what, std::generic_category().message(err));
}

// The child's environment: ours, plus the non-interactive settings (16 § Processes) so git
// never prompts for credentials, opens a pager or locks the index just to look, and minus the
// provider keys.
std::vector<std::string> child_env(const SecretEnv* secrets) {
    constexpr std::array<std::string_view, 4> forced{
        "GIT_TERMINAL_PROMPT=0", "GIT_PAGER=cat", "PAGER=cat", "GIT_OPTIONAL_LOCKS=0"};
    const auto kept = secrets != nullptr ? secrets->names() : std::vector<std::string>{};
    std::vector<std::string> env;
    for (char** e = environ; *e != nullptr; ++e) {
        const std::string_view entry{*e};
        bool overridden = std::ranges::contains(kept, entry.substr(0, entry.find('=')));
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

// Keeps the first `out_cap` bytes of stdout and the last kErrorTail bytes of stderr.
class Kept {
public:
    Kept(std::size_t out_cap, const config::Scrubber* known)
        : out_cap_(out_cap), reach_(config::longest_secret(known)), known_(known) {}

    void add(bool is_out, std::string_view chunk) {
        if (is_out) {
            const auto most = out_cap_ + reach_;
            out_.append(chunk.substr(0, most - std::min(most, out_.size())));
        } else {
            tools::keep_end(err_, chunk, kErrorTail + reach_);
        }
    }

    // What is over the caps goes now, when it is known what key a cut would go through.
    void into(CommandResult& result) && {
        result.truncated = out_.size() > out_cap_ || err_.size() > kErrorTail;
        out_.resize(config::first_bytes(out_, out_cap_, known_).size());
        result.out = std::move(out_);
        result.err = config::Said(std::move(err_), kErrorTail, known_);
    }

private:
    std::size_t out_cap_;
    std::size_t reach_; // how far a key goes on behind a cut, or in front of it
    const config::Scrubber* known_;
    std::string out_;
    std::string err_;
};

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
drain(int out_fd, int err_fd, pid_t group, Deadline& deadline, Kept& kept) {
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
                kept.add(i == 0, std::string_view{buf.data(), static_cast<std::size_t>(n)});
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
    if (os::pipe2(out_pipe.data(), O_CLOEXEC) != 0) {
        return std::unexpected(errno_text("pipe", errno));
    }
    Fd out_read{out_pipe[0]};
    Fd out_write{out_pipe[1]};
    if (os::pipe2(err_pipe.data(), O_CLOEXEC) != 0) {
        return std::unexpected(errno_text("pipe", errno));
    }
    Fd err_read{err_pipe[0]};
    Fd err_write{err_pipe[1]};

    const auto exe = argv[0].contains('/') ? argv[0] : tools::find_program(argv[0]).string();
    const auto watch = guard_watch(owner.guard);
    const auto started =
        exe.empty() ? std::unexpected(ENOENT)
                    : proc::spawn({.exe = exe,
                                   .argv = {argv.begin(), argv.end()},
                                   .env = owner.env ? *owner.env : child_env(owner.secrets),
                                   .cwd = cwd.string(),
                                   .out = out_write.get(),
                                   .err = err_write.get()},
                                  watch);
    if (!started) {
        return std::unexpected(errno_text(std::format("spawn {}", argv[0]), started.error()));
    }
    const pid_t pid = *started;
    out_write.reset();
    err_write.reset();

    Kept kept{owner.out_cap, owner.scrubber ? owner.scrubber() : nullptr};
    Deadline deadline{timeout, owner};
    const auto drained = drain(out_read.get(), err_read.get(), pid, deadline, kept);
    // The exit is bounded by the same deadline: a child that closed its output early (a setup
    // script logging to a file) still cannot outlive it.
    std::expected<bool, std::string> exited = false;
    if (drained) {
        exited = exits_by(pid, deadline);
    }
    // The child leads its group and its session and is not reaped yet, so both are still ours: what
    // it left running in the background ends with it, on success too.
    const bool asked = deadline.stopped() && owner.grace.count() > 0;
    if (asked) {
        wait_for_all(pid, deadline.at());
    } else if (!exited.value_or(false)) {
        signal_all(pid, SIGTERM);
        wait_for_all(pid, std::chrono::steady_clock::now() + kPutAway);
    }
    signal_all(pid, SIGKILL);
    watch.ended(pid);
    int raw = 0;
    while (::waitpid(pid, &raw, 0) < 0) {
        if (errno != EINTR) {
            return std::unexpected(errno_text("waitpid", errno));
        }
    }
    CommandResult result;
    std::move(kept).into(result);
    if (asked) {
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
        constexpr std::chrono::minutes kMinute{1};
        return std::unexpected(timeout % kMinute == timeout.zero()
                                   ? std::format("{} timed out after {}",
                                                 argv[0],
                                                 std::chrono::floor<std::chrono::minutes>(timeout))
                                   : std::format("{} timed out after {}", argv[0], timeout));
    }
    result.exit = WIFEXITED(raw) ? WEXITSTATUS(raw) : -1;
    return result;
}

} // namespace lol::app
