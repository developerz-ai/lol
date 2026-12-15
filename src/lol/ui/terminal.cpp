#include "lol/ui/terminal.hpp"

#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <format>
#include <string>
#include <system_error>

namespace lol::ui {

namespace {

constexpr std::array kFatalSignals{
    SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};

// Process-wide restore state, read by signal handlers: only lock-free atomics and plain data
// written before `armed` is set.
struct RestoreState {
    std::atomic<bool> armed{false};
    int fd = -1;
    termios saved{};
    std::array<struct sigaction, kFatalSignals.size()> previous{};
    struct sigaction previous_winch{};
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): signal handlers can only reach
// globals; these are the terminal's restore record and the resize flag.
RestoreState g_restore;
std::atomic<bool> g_resized{false};
std::atomic<bool> g_atexit_registered{false};

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Async-signal-safe: write(2) and tcsetattr(3) only.
void restore_terminal() noexcept {
    if (!g_restore.armed.exchange(false)) {
        return;
    }
    // End a synchronized update, reset scroll margins and colours, show the cursor.
    static constexpr std::string_view kReset = "\x1b[?2026l\x1b[r\x1b[0m\x1b[?25h";
    [[maybe_unused]] const auto written = ::write(g_restore.fd, kReset.data(), kReset.size());
    ::tcsetattr(g_restore.fd, TCSANOW, &g_restore.saved);
}

void on_fatal(int sig, siginfo_t* /*info*/, void* /*context*/) {
    restore_terminal();
    for (std::size_t i = 0; i < kFatalSignals.size(); ++i) {
        if (kFatalSignals.at(i) == sig) {
            ::sigaction(sig, &g_restore.previous.at(i), nullptr);
        }
    }
    // Blocked until this handler returns, then delivered with the previous disposition.
    if (::raise(sig) != 0) {
        ::_exit(128 + sig); // could not re-raise: still end the way a fatal signal would
    }
}

void on_winch(int /*sig*/) {
    g_resized.store(true);
}

void restore_at_exit() {
    restore_terminal();
}

Error io_error(std::string_view what) {
    return Error{.code = Code::io,
                 .message = std::format(
                     "{}: {}", what, std::error_code(errno, std::generic_category()).message()),
                 .fix = ""};
}

} // namespace

std::expected<void, Error> FdSink::write(std::string_view bytes) {
    while (!bytes.empty()) {
        const auto n = ::write(fd_, bytes.data(), bytes.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(io_error("terminal write failed"));
        }
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return {};
}

std::optional<Size> terminal_size(int fd) noexcept {
    winsize ws{};
    if (::ioctl(fd, TIOCGWINSZ, &ws) != 0 || ws.ws_row == 0 || ws.ws_col == 0) {
        return std::nullopt;
    }
    return Size{.rows = ws.ws_row, .cols = ws.ws_col};
}

std::expected<RawMode, Error> RawMode::enter(int fd) {
    termios saved{};
    if (::tcgetattr(fd, &saved) != 0) {
        return std::unexpected(
            Error{.code = Code::not_tty, .message = "raw mode needs a terminal", .fix = ""});
    }
    termios raw = saved;
    raw.c_iflag &= ~static_cast<tcflag_t>(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cflag |= CS8;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (::tcsetattr(fd, TCSANOW, &raw) != 0) {
        return std::unexpected(io_error("could not enter raw mode"));
    }
    return RawMode{fd, saved};
}

RawMode::RawMode(RawMode&& other) noexcept : fd_(other.fd_), saved_(other.saved_) {
    other.fd_ = -1;
}

RawMode::~RawMode() {
    if (fd_ >= 0) {
        // Nothing to report to: restoring is all a destructor can do, and it is all it must do.
        ::tcsetattr(fd_, TCSANOW, &saved_);
    }
}

std::expected<TerminalGuard, Error> TerminalGuard::install(int fd) {
    if (g_restore.armed.load()) {
        return std::unexpected(Error{
            .code = Code::busy, .message = "a terminal guard is already installed", .fix = ""});
    }
    if (::isatty(fd) == 0 || ::tcgetattr(fd, &g_restore.saved) != 0) {
        return std::unexpected(Error{
            .code = Code::not_tty, .message = "the terminal guard needs a terminal", .fix = ""});
    }
    g_restore.fd = fd;

    struct sigaction fatal{};
    fatal.sa_sigaction = &on_fatal;
    fatal.sa_flags = SA_SIGINFO | SA_RESTART;
    ::sigemptyset(&fatal.sa_mask);
    for (std::size_t i = 0; i < kFatalSignals.size(); ++i) {
        if (::sigaction(kFatalSignals.at(i), &fatal, &g_restore.previous.at(i)) != 0) {
            const auto err = io_error("could not install a signal handler");
            for (std::size_t k = 0; k < i; ++k) {
                ::sigaction(kFatalSignals.at(k), &g_restore.previous.at(k), nullptr);
            }
            return std::unexpected(err);
        }
    }
    struct sigaction winch{};
    winch.sa_handler = &on_winch;
    winch.sa_flags = SA_RESTART;
    ::sigemptyset(&winch.sa_mask);
    ::sigaction(SIGWINCH, &winch, &g_restore.previous_winch);

    if (!g_atexit_registered.exchange(true)) {
        if (std::atexit(&restore_at_exit) != 0) {
            g_atexit_registered.store(false);
        }
    }
    g_restore.armed.store(true);
    return TerminalGuard{};
}

TerminalGuard::TerminalGuard(TerminalGuard&& other) noexcept : owner_(other.owner_) {
    other.owner_ = false;
}

TerminalGuard::~TerminalGuard() {
    if (!owner_) {
        return;
    }
    restore_terminal();
    for (std::size_t i = 0; i < kFatalSignals.size(); ++i) {
        ::sigaction(kFatalSignals.at(i), &g_restore.previous.at(i), nullptr);
    }
    ::sigaction(SIGWINCH, &g_restore.previous_winch, nullptr);
}

bool TerminalGuard::take_resize() noexcept {
    return g_resized.exchange(false);
}

std::expected<std::size_t, Error> cursor_row(int in, Sink& out, std::chrono::milliseconds timeout) {
    if (auto w = out.write("\x1b[6n"); !w) {
        return std::unexpected(std::move(w.error()));
    }
    std::string reply;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (reply.find('R') == std::string::npos) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            return std::unexpected(Error{
                .code = Code::io, .message = "the terminal did not report the cursor", .fix = ""});
        }
        pollfd p{.fd = in, .events = POLLIN, .revents = 0};
        const auto ready = ::poll(&p, 1, static_cast<int>(left.count()));
        if (ready < 0 && errno != EINTR) {
            return std::unexpected(io_error("poll on the terminal failed"));
        }
        if (ready <= 0) {
            continue;
        }
        std::array<char, 64> buf{};
        const auto n = ::read(in, buf.data(), buf.size());
        if (n <= 0) {
            return std::unexpected(io_error("reading the cursor position failed"));
        }
        reply.append(buf.data(), static_cast<std::size_t>(n));
    }
    // The reply is ESC [ row ; col R, possibly after bytes the user typed.
    const auto start = reply.rfind("\x1b[");
    std::size_t row = 0;
    if (start != std::string::npos) {
        const auto* first = reply.data() + start + 2;
        const auto [ptr, ec] = std::from_chars(first, reply.data() + reply.size(), row);
        if (ec == std::errc{} && ptr != first && *ptr == ';') {
            return row;
        }
    }
    return std::unexpected(
        Error{.code = Code::invalid, .message = "unreadable cursor position report", .fix = ""});
}

std::expected<std::vector<Key>, Error> read_keys(int fd, std::chrono::milliseconds timeout) {
    pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
    const auto ready = ::poll(&p, 1, static_cast<int>(timeout.count()));
    if (ready < 0) {
        if (errno == EINTR) {
            return std::vector<Key>{};
        }
        return std::unexpected(io_error("poll on the terminal failed"));
    }
    if (ready == 0) {
        return std::vector<Key>{};
    }
    std::array<char, 256> buf{};
    const auto n = ::read(fd, buf.data(), buf.size());
    if (n < 0) {
        if (errno == EINTR) {
            return std::vector<Key>{};
        }
        return std::unexpected(io_error("reading the terminal failed"));
    }
    if (n == 0) {
        return std::unexpected(
            Error{.code = Code::io, .message = "the terminal closed its input", .fix = ""});
    }
    return decode_keys(std::string_view{buf.data(), static_cast<std::size_t>(n)});
}

std::expected<std::unique_ptr<TtyKeys>, Error> TtyKeys::open(int fd) {
    auto raw = RawMode::enter(fd);
    if (!raw) {
        return std::unexpected(std::move(raw.error()));
    }
    return std::make_unique<TtyKeys>(fd, std::move(*raw));
}

} // namespace lol::ui
