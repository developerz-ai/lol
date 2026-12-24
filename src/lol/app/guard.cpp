#include "lol/app/guard.hpp"

#include "lol/app/log.hpp"
#include "lol/config/scratchpad.hpp"
#include "lol/os/process.hpp"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <climits>

#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <format>
#include <string_view>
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

// The terminal the guard puts back as it was (fd 4), when lol had one.
constexpr int kTty = 4;

// One line of the pipe: `+<pgid>`, `-<pgid>`, or `=<dir>` (the scratchpad, opened as it is read;
// `=` alone: none). One atomic write at most, so never a line torn by another thread's.
constexpr std::size_t kLine = PIPE_BUF;

// The guard's end, after the groups: a tool still writing in the scratchpad would leave it not
// empty.
[[noreturn]] void finish(int parent_fd, const char* name, int pad_fd) {
    if (pad_fd >= 0 && parent_fd >= 0) {
        std::array<config::DirLevel, config::kExitDepth> walk{};
        (void)config::remove_dir(parent_fd, name, pad_fd, walk);
    }
    ::_exit(0);
}

[[noreturn]] void guard_main(int in,
                             std::chrono::milliseconds::rep grace_ms,
                             const termios* terminal,
                             const sigset_t& mask) {
    // Own group: a Ctrl-C at the terminal reaches lol, not the guard.
    (void)::setpgid(0, 0);
    // Its only end is the pipe's EOF: `pkill lol` or a TERM to the group must not take it first,
    // or a tool's process outlives lol.
    for (const int sig : {SIGINT,
                          SIGHUP,
                          SIGQUIT,
                          SIGTSTP,
                          SIGPIPE,
                          SIGTTIN,
                          SIGTTOU,
                          SIGTERM,
                          SIGUSR1,
                          SIGUSR2,
                          SIGALRM}) {
        (void)::signal(sig, SIG_IGN);
    }
    (void)::pthread_sigmask(SIG_SETMASK, &mask, nullptr); // what came meanwhile is ignored now
    // The pipe goes to fd 3 before anything else is opened (start() keeps it above 2), the
    // terminal to fd 4.
    if (in != 3) {
        (void)::dup2(in, 3);
    }
    const bool tty = terminal != nullptr && ::dup2(0, kTty) == kTty;
    // Nothing of lol's stays open here (a pty or pipe held by the guard would delay EOF).
    const int null = ::open("/dev/null", O_RDWR);
    if (null >= 0) {
        (void)::dup2(null, 0);
        (void)::dup2(null, 1);
        (void)::dup2(null, 2);
    }
    // A kernel before 5.9 has none, and another guard's pipe left open here would keep that guard
    // from ever seeing EOF.
    if (os::close_range(5U, ~0U) != 0) {
        close_from(5);
    }
    if (!tty) {
        (void)::close(kTty);
    }

    std::array<pid_t, kMaxGroups> groups{};
    std::size_t count = 0;
    std::array<char, 512> buf{};
    std::array<char, kLine> line{};
    std::array<char, kLine> pad{}; // the scratchpad's path, NUL-terminated
    int pad_fd = -1;               // and the directory itself, open since its line came: none, -1
    int parent_fd = -1;            // the directory it is in, whose mount it must be on
    const char* pad_name = "";     // its name there, in `pad`
    std::size_t len = 0;
    bool cut = false; // the line was longer than kLine: it is dropped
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
                } else {
                    cut = true;
                }
                continue;
            }
            if (len > 0 && line[0] == '=') {
                // `=<dev> <ino> <path>`: the directory lol made, by its identity. The path is
                // opened and kept only when it still is that directory, so one moved and replaced
                // before this line was read is never touched. A line cut short is never opened:
                // the guard then deletes none.
                for (int* fd : {&pad_fd, &parent_fd}) {
                    if (*fd >= 0) {
                        (void)::close(*fd);
                        *fd = -1;
                    }
                }
                pad[0] = '\0';
                std::size_t j = 1;
                const auto number = [&] {
                    std::uint64_t value = 0;
                    for (; j < len && line[j] >= '0' && line[j] <= '9'; ++j) {
                        value = value * 10 + static_cast<std::uint64_t>(line[j] - '0');
                    }
                    const bool ended = j < len && line[j] == ' ';
                    ++j;
                    return ended ? value : 0;
                };
                const std::uint64_t dev = number();
                const std::uint64_t ino = number();
                if (!cut && ino != 0 && j < len) {
                    std::memcpy(pad.data(), &line[j], len - j);
                    pad[len - j] = '\0';
                    pad_fd = ::open(pad.data(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                    struct stat st{};
                    if (pad_fd >= 0 &&
                        (::fstat(pad_fd, &st) != 0 ||
                         static_cast<std::uint64_t>(st.st_dev) != dev || st.st_ino != ino)) {
                        (void)::close(pad_fd);
                        pad_fd = -1;
                    }
                    // The parent, by the path up to the last `/` (lol's paths are absolute).
                    char* slash = std::strrchr(pad.data(), '/');
                    if (pad_fd >= 0 && slash != nullptr) {
                        *slash = '\0';
                        parent_fd = ::open(slash == pad.data() ? "/" : pad.data(),
                                           O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                        *slash = '/';
                        pad_name = slash + 1;
                    }
                }
                len = 0;
                cut = false;
                continue;
            }
            cut = false;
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
    // A kill -9 leaves the terminal as lol's line editor set it: no echo, raw keys.
    if (tty) {
        (void)::tcsetattr(kTty, TCSANOW, terminal);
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
            finish(
                parent_fd, pad_name, pad_fd); // no SIGKILL to a group id that may be another's now
        }
        sleep_ms(50);
    }
    for (std::size_t k = 0; k < count; ++k) {
        (void)::kill(-groups[k], SIGKILL);
    }
    finish(parent_fd, pad_name, pad_fd);
}

std::string errno_text(std::string_view what) {
    return std::format("{}: {}", what, std::generic_category().message(errno));
}

} // namespace

std::expected<ProcessGuard, std::string> ProcessGuard::start(std::chrono::milliseconds grace,
                                                             std::optional<termios> terminal) {
    std::array<int, 2> raw{};
    if (os::pipe2(raw.data(), O_CLOEXEC) != 0) {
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
    // The terminal as it was before any line editor: what a kill -9 must leave behind.
    if (!terminal && ::isatty(0) == 1) {
        terminal.emplace();
        if (::tcgetattr(0, &*terminal) != 0) {
            terminal.reset();
        }
    }
    // Signals wait until the child ignores them: a TERM right at the start must not end it.
    sigset_t all{};
    sigset_t was{};
    sigfillset(&all);
    ::pthread_sigmask(SIG_BLOCK, &all, &was);
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(fds[1]);
        guard_main(fds[0], grace.count(), terminal ? &*terminal : nullptr, was);
    }
    ::pthread_sigmask(SIG_SETMASK, &was, nullptr);
    if (pid < 0) {
        const auto err = errno_text("guard fork");
        ::close(fds[0]);
        ::close(fds[1]);
        return std::unexpected(err);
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

std::expected<void, std::string> ProcessGuard::remove_at_exit(const std::filesystem::path& dir,
                                                              int dir_fd) {
    if (dir.empty()) {
        return write_line("=\n");
    }
    const auto& path = dir.native();
    struct stat st{};
    if (::fstat(dir_fd, &st) != 0) {
        return std::unexpected(errno_text(std::format("guard: {}", path)));
    }
    auto line = std::format("={} {} {}\n", st.st_dev, st.st_ino, path);
    if (path.contains('\n') || path.contains('\0') || line.size() > kLine) {
        return std::unexpected(std::format("refusing to leave {} to the guard", path));
    }
    return write_line(line);
}

std::expected<void, std::string> ProcessGuard::send(char op, pid_t pgid) {
    if (pgid <= 1) {
        return std::unexpected(std::format("refusing to guard process group {}", pgid));
    }
    return write_line(std::format("{}{}\n", op, pgid));
}

std::expected<void, std::string> ProcessGuard::write_line(const std::string& msg) {
    const std::scoped_lock lock(mutex_);
    const ssize_t n = ::write(fd_, msg.data(), msg.size()); // <= PIPE_BUF: atomic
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
