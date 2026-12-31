#include "lol/ui/terminal.hpp"

#include "ui_pty.hpp"
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

// Both ends of a pipe, closed on scope exit.
struct Pipe {
    int r = -1;
    int w = -1;

    Pipe() {
        std::array<int, 2> fds{};
        REQUIRE(::pipe(fds.data()) == 0);
        r = fds[0];
        w = fds[1];
    }

    Pipe(const Pipe&) = delete;
    Pipe& operator=(const Pipe&) = delete;
    Pipe(Pipe&&) = delete;
    Pipe& operator=(Pipe&&) = delete;

    ~Pipe() {
        close_write();
        ::close(r);
    }

    void close_write() {
        if (w >= 0) {
            ::close(w);
            w = -1;
        }
    }
};

// A pty pair, closed on scope exit.
struct Pty {
    int master = -1;
    int slave = -1;

    Pty() { REQUIRE(::openpty(&master, &slave, nullptr, nullptr, nullptr) == 0); }

    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;
    Pty(Pty&&) = delete;
    Pty& operator=(Pty&&) = delete;

    ~Pty() {
        ::close(master);
        ::close(slave);
    }
};

bool echo_on(int fd) {
    termios t{};
    REQUIRE(::tcgetattr(fd, &t) == 0);
    return (t.c_lflag & ECHO) != 0;
}

} // namespace

TEST_CASE("ui terminal: not a terminal is an error", "[ui]") {
    const Pipe p;
    const auto raw = RawMode::enter(p.r);
    REQUIRE_FALSE(raw.has_value());
    CHECK(raw.error().code == Code::not_tty);
    const auto guard = TerminalGuard::install(p.r);
    REQUIRE_FALSE(guard.has_value());
    CHECK(guard.error().code == Code::not_tty);
    CHECK_FALSE(terminal_size(p.r).has_value());
}

TEST_CASE("ui terminal: descriptors made blocking get their O_NONBLOCK back", "[ui]") {
    Pipe p;
    REQUIRE(::fcntl(p.r, F_SETFL, ::fcntl(p.r, F_GETFL) | O_NONBLOCK) == 0);
    const int w_flags = ::fcntl(p.w, F_GETFL);
    {
        const Blocking blocking({p.r, p.w});
        CHECK((::fcntl(p.r, F_GETFL) & O_NONBLOCK) == 0);
        CHECK(::fcntl(p.w, F_GETFL) == w_flags);
    }
    // The open file description is shared with whoever started lol: it is left as it was.
    CHECK((::fcntl(p.r, F_GETFL) & O_NONBLOCK) != 0);
    CHECK(::fcntl(p.w, F_GETFL) == w_flags);
}

TEST_CASE("ui terminal: a failed write is reported", "[ui]") {
    // Open for reading only: no write to it can land (macOS has no /dev/full).
    const int full = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    REQUIRE(full >= 0);
    FdSink sink{full};
    const auto r = sink.write("x");
    ::close(full);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::io);
}

TEST_CASE("ui terminal: FdSink writes everything", "[ui]") {
    const Pipe p;
    FdSink sink{p.w};
    REQUIRE(sink.write("hello"));
    std::array<char, 8> buf{};
    CHECK(::read(p.r, buf.data(), buf.size()) == 5);
    CHECK(std::string_view{buf.data(), 5} == "hello");
}

TEST_CASE("ui terminal: FdSink writes everything to a non-blocking fd whose reader is slow",
          "[ui]") {
    // A tty an earlier program left O_NONBLOCK: a full buffer is a wait, not a failed frame.
    const Pipe p;
    REQUIRE(::fcntl(p.w, F_SETFL, ::fcntl(p.w, F_GETFL) | O_NONBLOCK) == 0);
    const std::string frame(std::size_t{1} << 20U, 'x');
    std::size_t got = 0;
    std::jthread reader{[&] {
        std::array<char, 65536> buf{};
        while (got < frame.size()) {
            pollfd in{.fd = p.r, .events = POLLIN, .revents = 0};
            if (::poll(&in, 1, 5000) != 1) {
                return; // the writer gave up: nothing more comes
            }
            const auto n = ::read(p.r, buf.data(), buf.size());
            if (n <= 0) {
                return;
            }
            got += static_cast<std::size_t>(n);
        }
    }};
    FdSink sink{p.w};
    CHECK(sink.write(frame).has_value());
    reader.join();
    CHECK(got == frame.size());
}

TEST_CASE("ui terminal: a terminal that nobody reads holds no run up, and gets all of it later",
          "[ui]") {
    const Pty pty;
    const auto flags = ::fcntl(pty.slave, F_GETFL);
    FdSink sink{pty.slave};
    std::string sent;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 20'000; ++i) { // far more than any terminal has room for
        const auto line = std::format("line {} of a run that goes on\n", i);
        sent += line;
        REQUIRE(sink.write(line));
    }
    CHECK(std::chrono::steady_clock::now() - t0 < 30s); // it used to stand still for good
    CHECK(sink.caught_up() == false);
    CHECK(::fcntl(pty.slave, F_GETFL) == flags); // as the program that started lol has it

    std::string got;
    std::thread reader([&] {
        std::array<char, 4096> buf{};
        while (std::ranges::count(got, '\n') < 20'000) {
            const auto n = ::read(pty.master, buf.data(), buf.size());
            if (n <= 0) {
                return;
            }
            got.append(buf.data(), static_cast<std::size_t>(n));
        }
    });
    const auto all = sink.catch_up();
    reader.join();
    REQUIRE(all);
    CHECK(sink.caught_up() == true);
    std::erase(got, '\r'); // the terminal's own
    CHECK(got == sent);
}

TEST_CASE("ui terminal: what a slow terminal has not taken yet reaches it when lol leaves",
          "[ui]") {
    const Pty pty;
    std::string got;
    std::optional<FdSink> sink{std::in_place, pty.slave};
    while (sink->caught_up() == true) {
        REQUIRE(sink->write(std::string(1'000, 'x')));
    }
    REQUIRE(sink->write("the last words\n"));
    std::thread reader([&] {
        std::array<char, 4096> buf{};
        while (!got.contains("words")) {
            const auto n = ::read(pty.master, buf.data(), buf.size());
            if (n <= 0) {
                return;
            }
            got.append(buf.data(), static_cast<std::size_t>(n));
        }
    });
    sink.reset();
    reader.join();
    CHECK(got.contains("the last words"));
}

TEST_CASE("ui terminal: raw mode is undone by its destructor, also after a move", "[ui]") {
    const Pty pty;
    REQUIRE(echo_on(pty.slave));
    {
        auto raw = RawMode::enter(pty.slave);
        REQUIRE(raw.has_value());
        CHECK_FALSE(echo_on(pty.slave));
        const RawMode moved{std::move(*raw)};
        CHECK_FALSE(echo_on(pty.slave));
    }
    CHECK(echo_on(pty.slave));
}

TEST_CASE("ui terminal: one guard at a time, restored on destruction", "[ui]") {
    const Pty pty;
    {
        auto guard = TerminalGuard::install(pty.slave);
        REQUIRE(guard.has_value());
        const auto second = TerminalGuard::install(pty.slave);
        REQUIRE_FALSE(second.has_value());
        CHECK(second.error().code == Code::busy);
        const TerminalGuard moved{std::move(*guard)};
    }
    auto again = TerminalGuard::install(pty.slave);
    CHECK(again.has_value());
}

TEST_CASE("ui terminal: only screen signals restart an interrupted read",
          "[ui][pty][concurrency]") {
    const Pty pty;
    const auto action_for = [](int sig) {
        struct sigaction action{};
        REQUIRE(::sigaction(sig, nullptr, &action) == 0);
        return action;
    };
    const auto check_action = [&](int sig, bool restart) {
        CAPTURE(sig);
        const auto before = action_for(sig);
        {
            const auto guard = TerminalGuard::install(pty.slave);
            REQUIRE(guard.has_value());
            const auto active = action_for(sig);
            CHECK(((active.sa_flags & SA_RESTART) != 0) == restart);
            CHECK(((active.sa_flags & SA_SIGINFO) != 0) == !restart);
        }
        const auto after = action_for(sig);
        constexpr int kFlags = SA_RESTART | SA_SIGINFO;
        CHECK((after.sa_flags & kFlags) == (before.sa_flags & kFlags));
        if ((before.sa_flags & SA_SIGINFO) != 0) {
            CHECK(after.sa_sigaction == before.sa_sigaction);
        } else {
            CHECK(after.sa_handler == before.sa_handler);
        }
    };
    for (const int sig :
         {SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT}) {
        check_action(sig, false);
    }
    for (const int sig : {SIGCONT, SIGTSTP, SIGWINCH}) {
        check_action(sig, true);
    }
}

TEST_CASE("ui terminal: a fatal signal restores the terminal before it kills",
          "[ui][pty][concurrency]") {
    test::PtyChild child{24, 80, [] {
                             auto guard = TerminalGuard::install(STDIN_FILENO);
                             auto raw = RawMode::enter(STDIN_FILENO);
                             if (!guard || !raw) {
                                 return 3;
                             }
                             static constexpr std::string_view kReady = "raw\n";
                             if (::write(STDOUT_FILENO, kReady.data(), kReady.size()) < 0) {
                                 return 5;
                             }
                             if (::raise(SIGTERM) != 0) {
                                 return 6;
                             }
                             return 4; // not reached: SIGTERM's default action ends the process
                         }};
    REQUIRE(child.ok());
    REQUIRE(child.wait_for("raw"));
    CHECK(child.wait_exit() == 128 + SIGTERM);
    CHECK(child.output().find("\x1b[?25h") != std::string::npos); // cursor shown again
    CHECK(child.output().contains("\x1b[?2004l"));
    // The shell goes on below what was on the screen, and nothing moved the cursor to its top.
    CHECK(child.output().contains("\r\n\x1b[J"));
    CHECK_FALSE(child.output().contains("\x1b[r"));
    CHECK(echo_on(child.terminal()));
}

TEST_CASE("ui terminal: a fatal signal gives back the title lol pushed, and only then",
          "[ui][pty][concurrency]") {
    for (const bool pushed : {true, false}) {
        INFO("title pushed: " << pushed);
        test::PtyChild child{24, 80, [pushed] {
                                 auto guard = TerminalGuard::install(STDIN_FILENO);
                                 auto raw = RawMode::enter(STDIN_FILENO);
                                 if (!guard || !raw) {
                                     return 3;
                                 }
                                 TerminalGuard::title_pushed(pushed);
                                 static constexpr std::string_view kReady = "raw\n";
                                 if (::write(STDOUT_FILENO, kReady.data(), kReady.size()) < 0) {
                                     return 5;
                                 }
                                 if (::raise(SIGTERM) != 0) {
                                     return 6;
                                 }
                                 return 4; // not reached
                             }};
        REQUIRE(child.ok());
        REQUIRE(child.wait_for("raw"));
        CHECK(child.wait_exit() == 128 + SIGTERM);
        CHECK(child.output().contains("\x1b[23;2t") == pushed);
    }
}

TEST_CASE("ui terminal: with stdin read-only, a fatal signal still gives back the title on stdout",
          "[ui][pty][concurrency]") {
    test::PtyChild child{24, 80, [] {
                             // `lol </dev/tty`: the same terminal, opened for reading only.
                             const char* tty =
                                 ::ttyname(STDIN_FILENO); // NOLINT(concurrency-mt-unsafe)
                             const int ro = tty == nullptr ? -1 : ::open(tty, O_RDONLY | O_CLOEXEC);
                             if (ro < 0 || ::dup2(ro, STDIN_FILENO) < 0) {
                                 return 7;
                             }
                             ::close(ro);
                             auto guard = TerminalGuard::install(STDIN_FILENO, STDOUT_FILENO);
                             auto raw = RawMode::enter(STDIN_FILENO);
                             if (!guard || !raw) {
                                 return 3;
                             }
                             TerminalGuard::title_pushed(true);
                             static constexpr std::string_view kReady = "raw\n";
                             if (::write(STDOUT_FILENO, kReady.data(), kReady.size()) < 0) {
                                 return 5;
                             }
                             if (::raise(SIGTERM) != 0) {
                                 return 6;
                             }
                             return 4; // not reached
                         }};
    REQUIRE(child.ok());
    REQUIRE(child.wait_for("raw"));
    CHECK(child.wait_exit() == 128 + SIGTERM);
    CHECK(child.output().contains("\x1b[23;2t"));
    CHECK(child.output().contains("\x1b[?25h"));
}

TEST_CASE("ui terminal: a fatal signal while another writer holds the terminal still ends paste "
          "mode",
          "[ui][pty][concurrency]") {
    test::PtyChild child{24, 80, [] {
                             auto guard = TerminalGuard::install(STDIN_FILENO);
                             auto raw = RawMode::enter(STDIN_FILENO);
                             FdSink out{STDOUT_FILENO};
                             if (!guard || !raw || !mark_pastes(out) || !out.write("raw\n")) {
                                 return 3;
                             }
                             // A frame being drawn: blocked, as nobody reads yet, and inside
                             // write(2) it holds the terminal's write lock. A process, not a
                             // thread: TSan allows no thread in a fork of a threaded process.
                             const pid_t writer = ::fork();
                             if (writer == 0) {
                                 const std::string frame(std::size_t{1} << 20U, 'x');
                                 [[maybe_unused]] const auto n =
                                     ::write(STDOUT_FILENO, frame.data(), frame.size());
                                 ::_exit(0);
                             }
                             if (writer < 0) {
                                 return 5;
                             }
                             std::this_thread::sleep_for(100ms);
                             if (::raise(SIGTERM) != 0) {
                                 return 6;
                             }
                             return 4; // not reached
                         }};
    REQUIRE(child.ok());
    REQUIRE(child.wait_for("raw"));
    std::this_thread::sleep_for(300ms); // the signal comes while the frame is stuck
    CHECK(child.wait_exit() == 128 + SIGTERM);
    REQUIRE(child.output().contains("\x1b[?2004l"));
    CHECK(child.output().rfind("\x1b[?2004l") > child.output().rfind("\x1b[?2004h"));
    CHECK(echo_on(child.terminal()));
}

TEST_CASE("ui terminal: what nobody read does not reach the shell", "[ui][pty]") {
    test::PtyChild child{24, 80, [] {
                             {
                                 auto guard = TerminalGuard::install(STDIN_FILENO);
                                 auto raw = RawMode::enter(STDIN_FILENO);
                                 FdSink out{STDOUT_FILENO};
                                 if (!guard || !raw || !mark_pastes(out) || !out.write("raw\n")) {
                                     return 3;
                                 }
                                 if (!read_keys(STDIN_FILENO, 5s)) {
                                     return 4;
                                 }
                             }
                             int unread = -1; // of what the shell would get
                             return ::ioctl(STDIN_FILENO, FIONREAD, &unread) == 0 && unread == 0
                                        ? 0
                                        : 5;
                         }};
    REQUIRE(child.ok());
    REQUIRE(child.wait_for("raw"));
    CHECK(child.output().contains("\x1b[?2004h"));
    child.type(std::string(60'000, 'x') + "\r"); // far more than lol or the terminal holds
    CHECK(child.wait_exit() == 0);
    CHECK(child.output().contains("\x1b[?2004l"));
}

TEST_CASE("ui terminal: exit() restores the terminal too", "[ui][pty]") {
    test::PtyChild child{24, 80, [] {
                             auto guard = TerminalGuard::install(STDIN_FILENO);
                             auto raw = RawMode::enter(STDIN_FILENO);
                             if (!guard || !raw) {
                                 return 3;
                             }
                             // Destructors do not run; the atexit hook does. The forked child
                             // has one thread, so exit() cannot race another.
                             std::exit(5); // NOLINT(concurrency-mt-unsafe)
                         }};
    REQUIRE(child.ok());
    CHECK(child.wait_exit() == 5);
    CHECK(echo_on(child.terminal()));
}

TEST_CASE("ui terminal: a window that changed its size and changed it back is counted",
          "[ui][pty]") {
    // The kernel tells a program of both; two that come together may count as one.
    test::PtyChild child{
        24, 80, [] {
            const auto until = [](const auto& done) {
                const auto deadline = std::chrono::steady_clock::now() + 10s;
                while (!done() && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(1ms);
                }
            };
            FdSink out{STDOUT_FILENO};
            {
                const auto guard = TerminalGuard::install(STDIN_FILENO);
                if (!guard || out.resizes() != 0 || !out.write("ready")) {
                    return 90;
                }
                until([&] { return out.resizes() > 0 && out.size() == Size{24, 80}; });
                if (out.resizes() == 0 || !out.write("counted")) {
                    return 91;
                }
            }
            struct sigaction now{};
            ::sigaction(SIGWINCH, nullptr, &now);
            return now.sa_handler == SIG_DFL ? 0 : 92; // as it was before the guard
        }};
    REQUIRE(child.ok());
    REQUIRE(child.wait_for("ready"));
    CHECK(terminal_size(child.terminal()) == Size{24, 80});
    child.resize(20, 80);
    child.resize(24, 80);
    CHECK(child.wait_for("counted"));
    CHECK(child.wait_exit() == 0);
}

TEST_CASE("ui terminal: quiet mode drops the echo and keeps Ctrl-C", "[ui]") {
    const Pty pty;
    {
        const auto quiet = RawMode::quiet(pty.slave);
        REQUIRE(quiet.has_value());
        termios t{};
        REQUIRE(::tcgetattr(pty.slave, &t) == 0);
        CHECK((t.c_lflag & (ECHO | ICANON)) == 0);
        CHECK((t.c_lflag & ISIG) != 0);
        CHECK((t.c_iflag & (ICRNL | IXON)) == 0);
        CHECK(t.c_cc[VSUSP] == _POSIX_VDISABLE);
    }
    CHECK(echo_on(pty.slave));
}

TEST_CASE("ui terminal: read_keys decodes, times out, and reports a closed input", "[ui]") {
    Pipe p;
    REQUIRE(::write(p.w, "\x1b[Aq", 4) == 4);
    const auto keys = read_keys(p.r, 100ms);
    REQUIRE(keys.has_value());
    CHECK(*keys == std::vector<Key>{Key{KeyKind::up}, Key{KeyKind::text, 'q'}});
    const auto none = read_keys(p.r, 10ms);
    REQUIRE(none.has_value());
    CHECK(none->empty());
    p.close_write();
    const auto closed = read_keys(p.r, 10ms);
    REQUIRE_FALSE(closed.has_value());
    CHECK(closed.error().code == Code::io);
}

TEST_CASE("ui terminal: a key split across reads is joined, a lone Esc is Esc", "[ui]") {
    const Pipe p;
    // 4095 text bytes then an arrow: the 4096-byte read ends after its ESC, the next takes `[A`.
    // Everything is in the pipe up front, so no thread timing is involved.
    const auto bytes = std::string(4095, 'a') + "\x1b[A";
    REQUIRE(::write(p.w, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
    const auto keys = read_keys(p.r, 100ms);
    REQUIRE(keys.has_value());
    using V = std::vector<Key>;
    auto want = V(4095, Key{.kind = KeyKind::text, .ch = 'a'});
    want.push_back(Key{.kind = KeyKind::up, .ch = 0});
    CHECK(keys.value_or(V{}) == want);

    REQUIRE(::write(p.w, "\x1b", 1) == 1);
    const auto esc = read_keys(p.r, 100ms);
    CHECK(esc.value_or(V{}) == V{Key{.kind = KeyKind::esc, .ch = 0}});
}

TEST_CASE("ui terminal: a paste longer than one read is one paste, its marks cut anywhere",
          "[ui]") {
    for (std::size_t pad = 4080; pad < 4100; ++pad) { // the end mark moves over the end of a read
        const Pipe p;
        const auto bytes = "\x1b[200~" + std::string(pad, 'a') + "\r\x1b[201~\x1b[A";
        REQUIRE(::write(p.w, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
        auto keys = read_keys(p.r, 100ms).value_or(std::vector<Key>{});
        if (const auto rest = read_keys(p.r, 0ms)) { // the arrow, when a read ended before it
            keys.insert(keys.end(), rest->begin(), rest->end());
        }
        INFO(pad);
        REQUIRE(keys.size() == 201); // what a paste may be here, then the arrow
        CHECK(keys.front() == Key{.kind = KeyKind::pasted, .ch = U'a'});
        CHECK(keys.back() == Key{.kind = KeyKind::up, .ch = 0});
    }
}

TEST_CASE("ui terminal: what was read before counts first, a half paste included", "[ui]") {
    const Pipe p;
    REQUIRE(::write(p.w, "\rb\x1b[201~\x1b[A", 11) == 11);
    const auto keys = read_keys(p.r, 100ms, "\x1b[200~1");
    CHECK(keys.value_or(std::vector<Key>{}) ==
          std::vector<Key>{Key{.kind = KeyKind::pasted, .ch = U'1'},
                           Key{.kind = KeyKind::pasted, .ch = U' '},
                           Key{.kind = KeyKind::pasted, .ch = U'b'},
                           Key{.kind = KeyKind::up, .ch = 0}});
}

TEST_CASE("ui terminal: a sequence that never ends does not hold read_keys", "[ui]") {
    const Pipe p;
    // An unterminated CSI longer than any key: decoded at once rather than waited on.
    const auto bytes = "\x1b[" + std::string(100, '1');
    REQUIRE(::write(p.w, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
    const auto keys = read_keys(p.r, 100ms);
    REQUIRE(keys.has_value());
    CHECK(keys.value_or(std::vector<Key>{}) ==
          std::vector<Key>{Key{.kind = KeyKind::other, .ch = 0}});
}
