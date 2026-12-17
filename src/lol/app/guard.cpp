#include "lol/app/guard.hpp"

#include "lol/app/log.hpp"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>
#include <ctime>
#include <format>
#include <system_error>

namespace lol::app {

namespace {

constexpr std::size_t kMaxGroups = 4096;

// Everything below runs in the forked child of a multi-threaded process: async-signal-safe
// calls only, no allocation, no locks.
void sleep_ms(long ms) {
    timespec ts{.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1'000'000};
    while (::nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

// One by one up to the descriptor limit.
void close_from(int first) {
    rlimit lim{};
    const bool known = ::getrlimit(RLIMIT_NOFILE, &lim) == 0 && lim.rlim_cur != RLIM_INFINITY;
    const auto top = known ? lim.rlim_cur : rlim_t{1} << 20U;
    for (auto fd = static_cast<rlim_t>(first); fd < top; ++fd) {
        (void)::close(static_cast<int>(fd));
    }
}

[[noreturn]] void guard_main(int in, std::chrono::milliseconds::rep grace_ms) {
    // Own group: a Ctrl-C at the terminal reaches lol, not the guard.
    (void)::setpgid(0, 0);
    for (const int sig : {SIGINT, SIGHUP, SIGQUIT, SIGTSTP, SIGPIPE, SIGTTIN, SIGTTOU}) {
        (void)::signal(sig, SIG_IGN);
    }
    // The pipe goes to fd 3 before anything else is opened (start() keeps it above 2).
    if (in != 3) {
        (void)::dup2(in, 3);
    }
    // Nothing of lol's stays open here (a pty or pipe held by the guard would delay EOF).
    const int null = ::open("/dev/null", O_RDWR);
    if (null >= 0) {
        (void)::dup2(null, 0);
        (void)::dup2(null, 1);
        (void)::dup2(null, 2);
    }
    // The raw syscall, like tools/process.cpp: a kernel before 5.9 has none, and another guard's
    // pipe left open here would keep that guard from ever seeing EOF.
    if (::syscall(SYS_close_range, 4U, ~0U, 0U) != 0) {
        close_from(4);
    }

    std::array<pid_t, kMaxGroups> groups{};
    std::size_t count = 0;
    std::array<char, 512> buf{};
    std::array<char, 32> line{};
    std::size_t len = 0;
    for (;;) {
        const ssize_t n = ::read(3, buf.data(), buf.size());
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break; // lol is gone
        }
        for (ssize_t i = 0; i < n; ++i) {
            const char c = buf[static_cast<std::size_t>(i)];
            if (c != '\n') {
                if (len < line.size()) {
                    line[len++] = c;
                }
                continue;
            }
            pid_t pgid = 0;
            for (std::size_t j = 1; j < len; ++j) {
                pgid = pgid * 10 + (line[j] - '0');
            }
            if (len > 1 && line[0] == '+' && count < groups.size()) {
                groups[count++] = pgid;
            } else if (len > 1 && line[0] == '-') {
                for (std::size_t k = 0; k < count; ++k) {
                    if (groups[k] == pgid) {
                        groups[k] = groups[--count];
                        break;
                    }
                }
            }
            len = 0;
        }
    }
    for (std::size_t k = 0; k < count; ++k) {
        (void)::kill(-groups[k], SIGTERM);
    }
    for (std::chrono::milliseconds::rep waited = 0; waited < grace_ms; waited += 50) {
        bool alive = false;
        for (std::size_t k = 0; k < count; ++k) {
            alive = alive || ::kill(-groups[k], 0) == 0;
        }
        if (!alive) {
            ::_exit(0);
        }
        sleep_ms(50);
    }
    for (std::size_t k = 0; k < count; ++k) {
        (void)::kill(-groups[k], SIGKILL);
    }
    ::_exit(0);
}

std::string errno_text(std::string_view what) {
    return std::format("{}: {}", what, std::generic_category().message(errno));
}

} // namespace

std::expected<ProcessGuard, std::string> ProcessGuard::start(std::chrono::milliseconds grace) {
    std::array<int, 2> raw{};
    if (::pipe2(raw.data(), O_CLOEXEC) != 0) {
        return std::unexpected(errno_text("guard pipe"));
    }
    // With stdin, stdout or stderr closed, pipe2 hands out 0..2: the child's /dev/null
    // redirect would then overwrite its read end, and lol's own prints would land in the write
    // end. Both ends move above the standard descriptors first.
    std::array<int, 2> fds{-1, -1};
    for (std::size_t i = 0; i < raw.size(); ++i) {
        fds[i] = ::fcntl(raw[i], F_DUPFD_CLOEXEC, 3);
    }
    const int dup_errno = errno;
    ::close(raw[0]);
    ::close(raw[1]);
    if (fds[0] < 0 || fds[1] < 0) {
        for (const int fd : fds) {
            if (fd >= 0) {
                ::close(fd);
            }
        }
        errno = dup_errno;
        return std::unexpected(errno_text("guard pipe"));
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        const auto err = errno_text("guard fork");
        ::close(fds[0]);
        ::close(fds[1]);
        return std::unexpected(err);
    }
    if (pid == 0) {
        ::close(fds[1]);
        guard_main(fds[0], grace.count());
    }
    ::close(fds[0]);
    return ProcessGuard(pid, fds[1]);
}

ProcessGuard::ProcessGuard(ProcessGuard&& other) noexcept : pid_(other.pid_), fd_(other.fd_) {
    other.pid_ = -1;
    other.fd_ = -1;
}

ProcessGuard::~ProcessGuard() {
    if (fd_ >= 0) {
        ::close(fd_); // EOF: the guard cleans up what is still listed and exits
    }
    if (pid_ > 0) {
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
    }
}

std::expected<void, std::string> ProcessGuard::watch(pid_t pgid) {
    return send('+', pgid);
}

std::expected<void, std::string> ProcessGuard::unwatch(pid_t pgid) {
    return send('-', pgid);
}

std::expected<void, std::string> ProcessGuard::send(char op, pid_t pgid) {
    if (pgid <= 1) {
        return std::unexpected(std::format("refusing to guard process group {}", pgid));
    }
    const auto msg = std::format("{}{}\n", op, pgid);
    const std::scoped_lock lock(mutex_);
    const ssize_t n = ::write(fd_, msg.data(), msg.size()); // < PIPE_BUF: atomic
    if (n != static_cast<ssize_t>(msg.size())) {
        return std::unexpected(errno_text("guard write"));
    }
    return {};
}

proc::GroupWatch guard_watch(ProcessGuard* guard) {
    const auto tell = [guard](std::expected<void, std::string> (ProcessGuard::*what)(pid_t)) {
        return [guard, what](pid_t group) {
            if (guard == nullptr) {
                return;
            }
            if (auto ok = (guard->*what)(group); !ok) {
                log::warn("guard: {}", ok.error());
            }
        };
    };
    return {.started = tell(&ProcessGuard::watch), .ended = tell(&ProcessGuard::unwatch)};
}

} // namespace lol::app
