#include "lol/ui/terminal.hpp"

#include "lol/ui/pastes.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <format>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace lol::ui {

namespace {

constexpr std::array kFatalSignals{
    SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};
constexpr std::array kJobSignals{SIGCONT, SIGTSTP};

// Process-wide restore state, read by signal handlers: only lock-free atomics and plain data
// written before `armed` is set. `owned` is taken first, atomically, so two installs can never
// both write the record.
struct RestoreState {
    std::atomic<bool> owned{false};
    std::atomic<bool> armed{false};
    std::atomic<bool> title_pushed{false};
    std::atomic<bool> knows_escapes{true};
    int fd = -1;  // the input: its mode is restored
    int out = -1; // where the reset bytes go
    termios saved{};
    std::array<struct sigaction, kFatalSignals.size()> previous{};
    std::array<struct sigaction, kJobSignals.size()> previous_job{};
    bool alone = false; // lol leads the session: no shell that could take the terminal
    std::atomic<std::size_t> taken{0};
    // The modes lol had the terminal in last, `now` the latest (-1: none yet). One thread at a time
    // writes, always a slot that `now` does not name, so a signal reads a whole one.
    std::array<termios, 4> modes{};
    std::atomic<int> now{-1};
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): signal handlers can only reach
// globals; this is the terminal's restore record.
RestoreState g_restore;
std::atomic<bool> g_atexit_registered{false};

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Writes `bytes` without blocking for long. Another thread in the middle of a write (a frame, the
// title) holds the terminal's write lock, and a non-blocking write then fails at once with EAGAIN:
// so it tries again, 1 ms apart, for at most a second. A terminal that stopped reading costs that
// second, not the exit. Async-signal-safe: write(2) and nanosleep(2) only.
void write_soon(int fd, std::string_view bytes) noexcept {
    constexpr int kTries = 1000;
    for (int tries = 0; !bytes.empty() && tries < kTries;) {
        const auto n = ::write(fd, bytes.data(), bytes.size());
        if (n > 0) {
            bytes.remove_prefix(static_cast<std::size_t>(n));
            continue;
        }
        if (n < 0 && errno != EAGAIN && errno != EINTR) {
            return;
        }
        ++tries;
        const timespec pause{.tv_sec = 0, .tv_nsec = 1'000'000};
        ::nanosleep(&pause, nullptr);
    }
}

// Async-signal-safe: tcsetattr(3), tcflush(3), fcntl(2), write(2) and nanosleep(2) only. `cut_off`:
// nobody closed the screen, so the cursor is in the middle of it.
void restore_terminal(bool cut_off) noexcept {
    if (!g_restore.armed.exchange(false)) {
        return;
    }
    // The mode first: it cannot block. The reset bytes are written non-blocking, so a terminal that
    // stopped reading cannot hang the exit.
    ::tcsetattr(g_restore.fd, TCSANOW, &g_restore.saved);
    ::tcflush(g_restore.fd, TCIFLUSH); // the rest of a paste is no input for the shell
    if (!g_restore.knows_escapes.load()) {
        return;
    }
    // End a synchronized update and bracketed paste, reset colours, show the cursor. Not the scroll
    // margins: lol sets none, and resetting them moves the cursor to the top of the window, over
    // what is there.
    static constexpr std::string_view kReset = "\x1b[?2026l\x1b[?2004l\x1b[0m\x1b[?25h";
    // On a line of its own, with the rows that were below it gone: the shell goes on there.
    static constexpr std::string_view kCutOff = "\x1b[?2026l\x1b[?2004l\x1b[0m\r\n\x1b[J\x1b[?25h";
    const auto reset = cut_off ? kCutOff : kReset;
    // The title from before lol, which Screen pushed: else the tab keeps lol's last one.
    static constexpr std::string_view kPopTitle = "\x1b]2;\x07\x1b[23;2t";
    const bool pop = g_restore.title_pushed.exchange(false);
    const int flags = ::fcntl(g_restore.out, F_GETFL);
    if (flags < 0) {
        return;
    }
    if (::fcntl(g_restore.out, F_SETFL, flags | O_NONBLOCK) == 0) {
        if (pop) {
            write_soon(g_restore.out, kPopTitle);
        }
        write_soon(g_restore.out, reset);
        ::fcntl(g_restore.out, F_SETFL, flags);
    }
}

// Reads and drops what is still coming in, e.g. the rest of a long paste, until the terminal is
// silent for a moment. Nothing waiting: returns at once.
void drop_input(int fd) noexcept {
    constexpr int kSilenceMs = 100;
    constexpr std::chrono::seconds kAtMost{3};
    pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
    termios raw{};
    if (::tcgetattr(fd, &raw) != 0) {
        return;
    }
    raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON); // else it shows, and only lines count
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (::tcsetattr(fd, TCSANOW, &raw) != 0) {
        return;
    }
    const auto until = std::chrono::steady_clock::now() + kAtMost;
    std::array<char, 4096> buf{};
    for (int wait = 0; ::poll(&p, 1, wait) > 0; wait = kSilenceMs) {
        if (::read(fd, buf.data(), buf.size()) <= 0 || std::chrono::steady_clock::now() > until) {
            return;
        }
    }
}

void on_fatal(int sig, siginfo_t* /*info*/, void* /*context*/) {
    restore_terminal(/*cut_off=*/true);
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

void restore_at_exit() {
    restore_terminal(/*cut_off=*/true); // the guard's destructor did not run
}

// What a RawMode turns off, and the line editor (isocline's tty_init_raw) as well.
constexpr tcflag_t kRawInput = BRKINT | ICRNL | INPCK | ISTRIP | IXON;
constexpr tcflag_t kRawLocal = ECHO | ICANON | IEXTEN | ISIG;

termios without(termios mode, tcflag_t input, tcflag_t local) noexcept {
    mode.c_iflag &= ~input;
    mode.c_lflag &= ~local;
    mode.c_cflag |= CS8;
    mode.c_cc[VMIN] = 1;
    mode.c_cc[VTIME] = 0;
    return mode;
}

void note_mode(const termios& mode) noexcept {
    const auto next = (g_restore.now.load() + 1) % static_cast<int>(g_restore.modes.size());
    g_restore.modes.at(static_cast<std::size_t>(next)) = mode;
    g_restore.now.store(next);
}

// `kill -TSTP` stops lol, as `kill -STOP` does by itself; then `fg` or `bg` wakes it.
// Async-signal-safe: tcgetpgrp(3), getpgrp(2), raise(3) and tcsetattr(3) only.
void on_job(int sig) {
    if (!g_restore.armed.load() || g_restore.alone) {
        return; // nobody to wake it, and nothing else wrote to the terminal
    }
    const int kept = errno;
    const auto front = ::tcgetpgrp(g_restore.fd);
    if (sig == SIGTSTP || (front >= 0 && front != ::getpgrp())) {
        // The signal that wakes it from here comes to this handler as well, and does the rest.
        [[maybe_unused]] const auto stopped = ::raise(SIGSTOP);
    } else {
        if (const auto now = g_restore.now.load(); now >= 0) {
            ::tcsetattr(g_restore.fd, TCSANOW, &g_restore.modes.at(static_cast<std::size_t>(now)));
        }
        g_restore.taken.fetch_add(1);
    }
    errno = kept;
}

// The handlers there were before, the first `fatal` and `job` ones.
void put_back(std::size_t fatal, std::size_t job) noexcept {
    for (std::size_t i = 0; i < fatal; ++i) {
        ::sigaction(kFatalSignals.at(i), &g_restore.previous.at(i), nullptr);
    }
    for (std::size_t i = 0; i < job; ++i) {
        ::sigaction(kJobSignals.at(i), &g_restore.previous_job.at(i), nullptr);
    }
}

Error io_error(std::string_view what) {
    return Error{.code = Code::io,
                 .message = std::format(
                     "{}: {}", what, std::error_code(errno, std::generic_category()).message()),
                 .fix = ""};
}

} // namespace

namespace {

// A write waits this long for a terminal that takes nothing. A slow one takes something sooner.
constexpr int kPatienceMs = 500;
// More than this is not kept: the next write waits. Text of days, as frames are not kept.
constexpr std::size_t kMostBehind = std::size_t{4} << 20U;

} // namespace

FdSink::FdSink(int fd) noexcept : fd_(fd) {
    std::array<char, 256> name{};
    if (::ttyname_r(fd, name.data(), name.size()) == 0) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open(2)
        own_ = ::open(name.data(), O_WRONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    }
}

FdSink::~FdSink() {
    // As long as it takes some of it. What a dead terminal does not take has nobody to tell.
    [[maybe_unused]] const auto rest = put_behind(kPatienceMs);
    if (own_ >= 0) {
        ::close(own_);
    }
}

std::expected<std::size_t, Error> FdSink::put(std::string_view bytes, int patience_ms) {
    const int to = own_ >= 0 ? own_ : fd_;
    std::size_t taken = 0;
    while (taken < bytes.size()) {
        const auto n = ::write(to, bytes.data() + taken, bytes.size() - taken);
        if (n > 0) {
            taken += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && errno != EAGAIN) { // EWOULDBLOCK is EAGAIN on Linux
            return std::unexpected(io_error("terminal write failed"));
        }
        pollfd out{.fd = to, .events = POLLOUT, .revents = 0};
        const auto ready = ::poll(&out, 1, patience_ms);
        if (ready == 0) {
            break;
        }
        if (ready < 0 && errno != EINTR) {
            return std::unexpected(io_error("terminal write failed"));
        }
    }
    return taken;
}

std::expected<void, Error> FdSink::put_behind(int patience_ms) {
    const auto taken = put(behind_, patience_ms);
    if (!taken) {
        return std::unexpected(taken.error());
    }
    behind_.erase(0, *taken);
    return {};
}

std::expected<void, Error> FdSink::write(std::string_view bytes) {
    if (!behind_.empty()) {
        behind_ += bytes;
        return put_behind(behind_.size() > kMostBehind ? -1 : 0);
    }
    const auto taken = put(bytes, own_ >= 0 ? kPatienceMs : -1);
    if (!taken) {
        return std::unexpected(taken.error());
    }
    behind_ = bytes.substr(*taken);
    return {};
}

std::expected<bool, Error> FdSink::caught_up() {
    return put_behind(0).transform([this] { return behind_.empty(); });
}

std::expected<void, Error> FdSink::catch_up() {
    return put_behind(-1);
}

std::size_t FdSink::taken() const {
    return g_restore.taken.load();
}

std::optional<Size> terminal_size(int fd) noexcept {
    winsize ws{};
    if (::ioctl(fd, TIOCGWINSZ, &ws) != 0 || ws.ws_row == 0 || ws.ws_col == 0) {
        return std::nullopt;
    }
    return Size{.rows = ws.ws_row, .cols = ws.ws_col};
}

std::expected<RawMode, Error> RawMode::enter(int fd) {
    return change(fd, kRawInput, kRawLocal);
}

std::expected<RawMode, Error> RawMode::quiet(int fd) {
    auto mode = change(fd, ICRNL | IXON, ECHO | ICANON);
    if (!mode) {
        return mode;
    }
    // Ctrl-Z would hand the shell a terminal without echo.
    termios now{};
    if (::tcgetattr(fd, &now) != 0) {
        return std::unexpected(io_error("could not turn off the suspend key"));
    }
    now.c_cc[VSUSP] = _POSIX_VDISABLE;
    if (::tcsetattr(fd, TCSANOW, &now) != 0) {
        return std::unexpected(io_error("could not turn off the suspend key"));
    }
    note_mode(now);
    return mode;
}

// Turns those flags off.
std::expected<RawMode, Error> RawMode::change(int fd, tcflag_t input, tcflag_t local) {
    termios saved{};
    if (::tcgetattr(fd, &saved) != 0) {
        return std::unexpected(
            Error{.code = Code::not_tty, .message = "raw mode needs a terminal", .fix = ""});
    }
    const auto raw = without(saved, input, local);
    if (::tcsetattr(fd, TCSANOW, &raw) != 0) {
        return std::unexpected(io_error("could not enter raw mode"));
    }
    note_mode(raw);
    return RawMode{fd, saved};
}

RawMode::RawMode(RawMode&& other) noexcept : fd_(other.fd_), saved_(other.saved_) {
    other.fd_ = -1;
}

RawMode::~RawMode() {
    if (fd_ >= 0) {
        // Nothing to report to: restoring is all a destructor can do, and it is all it must do.
        ::tcsetattr(fd_, TCSANOW, &saved_);
        note_mode(saved_);
    }
}

std::expected<TerminalGuard, Error> TerminalGuard::install(int fd, int out) {
    bool expected = false;
    if (!g_restore.owned.compare_exchange_strong(expected, true)) {
        return std::unexpected(Error{
            .code = Code::busy, .message = "a terminal guard is already installed", .fix = ""});
    }
    if (::isatty(fd) == 0 || ::tcgetattr(fd, &g_restore.saved) != 0) {
        g_restore.owned.store(false);
        return std::unexpected(Error{
            .code = Code::not_tty, .message = "the terminal guard needs a terminal", .fix = ""});
    }
    g_restore.fd = fd;
    g_restore.out = out < 0 ? fd : out;

    struct sigaction fatal{};
    fatal.sa_sigaction = &on_fatal;
    fatal.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&fatal.sa_mask);
    for (std::size_t i = 0; i < kFatalSignals.size(); ++i) {
        if (::sigaction(kFatalSignals.at(i), &fatal, &g_restore.previous.at(i)) != 0) {
            const auto err = io_error("could not install a signal handler");
            put_back(i, 0);
            g_restore.owned.store(false);
            return std::unexpected(err);
        }
    }

    g_restore.alone = ::getsid(0) == ::getpgrp();
    struct sigaction job{};
    job.sa_handler = &on_job;
    job.sa_flags = SA_RESTART;
    sigemptyset(&job.sa_mask);
    for (std::size_t i = 0; i < kJobSignals.size(); ++i) {
        if (::sigaction(kJobSignals.at(i), &job, &g_restore.previous_job.at(i)) != 0) {
            const auto err = io_error("could not install a signal handler");
            put_back(kFatalSignals.size(), i);
            g_restore.owned.store(false);
            return std::unexpected(err);
        }
    }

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
    drop_input(g_restore.fd);
    restore_terminal(/*cut_off=*/false);
    put_back(kFatalSignals.size(), kJobSignals.size());
    g_restore.knows_escapes.store(true);
    g_restore.owned.store(false); // only now may another guard take the record
}

Blocking::Blocking(std::initializer_list<int> fds) {
    for (const int fd : fds) {
        if (const int flags = ::fcntl(fd, F_GETFL);
            flags >= 0 && (flags & O_NONBLOCK) != 0 &&
            ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == 0) {
            restore_.emplace_back(fd, flags);
        }
    }
}

Blocking::~Blocking() {
    for (const auto& [fd, flags] : restore_) {
        ::fcntl(fd, F_SETFL, flags); // nothing to report to: lol is leaving
    }
}

void TerminalGuard::title_pushed(bool pushed) noexcept {
    g_restore.title_pushed.store(pushed);
}

void TerminalGuard::knows_escapes(bool knows) noexcept {
    g_restore.knows_escapes.store(knows);
}

EditorMode::EditorMode() noexcept {
    const auto now = g_restore.now.load();
    before_ = now >= 0 ? g_restore.modes.at(static_cast<std::size_t>(now)) : g_restore.saved;
    note_mode(without(before_, kRawInput, kRawLocal));
}

EditorMode::~EditorMode() {
    note_mode(before_);
}

namespace {

// Takes the first complete `ESC [ row ; col R` out of `reply` and returns its row; other bytes
// (keys the user typed, a lone `R`) stay.
std::optional<std::size_t> take_cursor_report(std::string& reply) {
    for (auto at = reply.find("\x1b["); at != std::string_view::npos;
         at = reply.find("\x1b[", at + 1)) {
        std::size_t row = 0;
        std::size_t col = 0;
        const auto* first = reply.data() + at + 2;
        const auto* end = reply.data() + reply.size();
        const auto r = std::from_chars(first, end, row);
        if (r.ec != std::errc{} || r.ptr == first || r.ptr == end || *r.ptr != ';') {
            continue;
        }
        const auto c = std::from_chars(r.ptr + 1, end, col);
        if (c.ec == std::errc{} && c.ptr != r.ptr + 1 && c.ptr != end && *c.ptr == 'R') {
            reply.erase(at, static_cast<std::size_t>(c.ptr + 1 - (reply.data() + at)));
            return row;
        }
    }
    return std::nullopt;
}

// Waits up to `timeout` for input on `fd`: true when there is some.
std::expected<bool, Error> wait_readable(int fd, std::chrono::milliseconds timeout) {
    pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
    const auto ready = ::poll(&p, 1, static_cast<int>(std::max<std::int64_t>(timeout.count(), 0)));
    if (ready < 0) {
        if (errno == EINTR) {
            return false;
        }
        return std::unexpected(io_error("poll on the terminal failed"));
    }
    return ready > 0;
}

} // namespace

std::expected<void, Error> ask_cursor(Sink& out) {
    return out.write("\x1b[6n");
}

std::expected<void, Error> mark_pastes(Sink& out) {
    return out.write("\x1b[?2004h");
}

std::expected<CursorAnswer, Error> cursor_row(int in,
                                              std::chrono::steady_clock::time_point deadline) {
    std::string reply;
    while (true) {
        if (const auto row = take_cursor_report(reply)) {
            return CursorAnswer{.row = row, .typed = std::move(reply)};
        }
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        // Past the deadline only what is there already counts, and no more than a few answers long.
        static constexpr std::size_t kMaxReply = 4096;
        const auto ready = wait_readable(in, left);
        if (!ready) {
            return std::unexpected(ready.error());
        }
        if (!*ready || reply.size() > kMaxReply) {
            if (left.count() > 0 && reply.size() <= kMaxReply) {
                continue;
            }
            return CursorAnswer{.row = std::nullopt, .typed = std::move(reply)};
        }
        std::array<char, 64> buf{};
        const auto n = ::read(in, buf.data(), buf.size());
        if (n <= 0) {
            return std::unexpected(io_error("reading the cursor position failed"));
        }
        reply.append(buf.data(), static_cast<std::size_t>(n));
    }
}

std::expected<std::vector<Key>, Error>
read_keys(int fd, std::chrono::milliseconds timeout, std::string typed) {
    using Clock = std::chrono::steady_clock;
    // A terminal sends a key's bytes together, but a read can still end inside them: wait this
    // long for the rest before an ESC counts as the Esc key.
    static constexpr std::chrono::milliseconds kRestOfKey{30};
    // A paste whose end mark never comes ends when the terminal is silent for this long.
    static constexpr std::chrono::milliseconds kPasteSilence{2000};
    // Longer than any key; a sequence that keeps growing past it is not one.
    static constexpr std::size_t kMaxPending = 64;
    std::string bytes = std::move(typed);
    bool pasting = false;
    std::size_t scanned = 0;                // the paste marks before this are counted
    std::optional<Clock::time_point> until; // for the rest of a key or a paste
    while (true) {
        while (true) {
            const auto at = bytes.find(pasting ? kPasteEnd : kPasteStart, scanned);
            if (at == std::string::npos) {
                break;
            }
            pasting = !pasting;
            scanned = at + kPasteStart.size();
            until.reset();
        }
        if (bytes.size() >= scanned + kPasteStart.size()) {
            scanned = bytes.size() - (kPasteStart.size() - 1); // a mark may be cut here
        }
        const auto now = Clock::now();
        if (pasting) {
            until = now + kPasteSilence; // from the last byte that came
        } else if (!bytes.empty()) {
            const auto tail = incomplete_tail(bytes);
            if (tail == 0 || tail > kMaxPending) {
                break;
            }
            until = until.value_or(now + kRestOfKey);
        }
        std::expected<bool, Error> ready = false;
        while (true) { // a resize interrupts the wait: that is no end of a paste
            const auto wait =
                until ? std::chrono::ceil<std::chrono::milliseconds>(*until - Clock::now())
                      : timeout;
            ready = wait_readable(fd, wait);
            if (!pasting || !ready || *ready || !until || Clock::now() >= *until) {
                break;
            }
        }
        if (!ready) {
            return std::unexpected(ready.error());
        }
        if (!*ready) {
            break; // nothing (more) arrived
        }
        std::array<char, 4096> buf{};
        const auto n = ::read(fd, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(io_error("reading the terminal failed"));
        }
        if (n == 0) {
            if (!bytes.empty()) {
                break; // keys that arrived before the input closed still count
            }
            return std::unexpected(
                Error{.code = Code::io, .message = "the terminal closed its input", .fix = ""});
        }
        bytes.append(buf.data(), static_cast<std::size_t>(n));
    }
    return decode_keys(bytes);
}

std::expected<std::unique_ptr<TtyKeys>, Error> TtyKeys::open(int fd, std::string typed) {
    auto raw = RawMode::enter(fd);
    if (!raw) {
        return std::unexpected(std::move(raw.error()));
    }
    return std::make_unique<TtyKeys>(fd, std::move(*raw), std::move(typed));
}

} // namespace lol::ui
