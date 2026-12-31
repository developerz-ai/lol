#pragma once

// A child process on its own pseudo-terminal, for testing what the UI does on a real tty: the
// parent types into the master side and reads what the child drew. RAII: the destructor kills
// and reaps the child and closes both ends.

#include "support/platform.hpp"
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace lol::ui::test {

class PtyChild {
public:
    // Runs `body` in a child whose stdin/stdout/stderr and controlling tty are a new pty of
    // `rows` × `cols`; the child exits with what `body` returns. Throws nothing: a failed setup
    // leaves `ok()` false.
    PtyChild(unsigned short rows, unsigned short cols, const std::function<int()>& body) {
        winsize ws{};
        ws.ws_row = rows;
        ws.ws_col = cols;
        if (::openpty(&master_, &slave_, nullptr, nullptr, &ws) != 0) {
            return;
        }
        pid_ = ::fork();
        if (pid_ == 0) {
            ::close(master_);
            // NOLINTNEXTLINE(concurrency-mt-unsafe): the forked child has one thread
            if (::login_tty(::dup(slave_)) != 0) {
                ::_exit(120);
            }
            ::close(slave_);
            // A program of its own, as lol is one: Catch's handlers came along, and the one that a
            // guard hands a fatal signal on to would report it, which no handler may do.
            for (const int sig : {SIGINT, SIGILL, SIGFPE, SIGSEGV, SIGTERM, SIGABRT}) {
                ::signal(sig, SIG_DFL);
            }
            // Hermetic: the runner's TERM may be unset or `dumb` (line editors then stop
            // editing), and COLUMNS/LINES would override the pty's size. The forked child has
            // one thread, so the environment calls cannot race.
            // NOLINTBEGIN(concurrency-mt-unsafe)
            ::setenv("TERM", "xterm-256color", 1);
            ::unsetenv("COLUMNS");
            ::unsetenv("LINES");
            ::unsetenv("NO_COLOR");
            // NOLINTEND(concurrency-mt-unsafe)
            ::_exit(body()); // _exit: the parent's atexit handlers and buffers are not ours to run
        }
    }

    PtyChild(const PtyChild&) = delete;
    PtyChild& operator=(const PtyChild&) = delete;
    PtyChild(PtyChild&&) = delete;
    PtyChild& operator=(PtyChild&&) = delete;

    ~PtyChild() {
        if (pid_ > 0 && !reaped_) {
            ::kill(pid_, SIGKILL);
        }
        // Before the wait: on macOS a process ends only once its terminal took what it wrote, or is
        // gone.
        if (master_ >= 0) {
            ::close(master_);
        }
        if (slave_ >= 0) {
            ::close(slave_);
        }
        if (pid_ > 0 && !reaped_) {
            int status = 0;
            ::waitpid(pid_, &status, 0);
        }
    }

    [[nodiscard]] bool ok() const { return pid_ > 0; }

    // To ask for the terminal's mode and size, after the child's end too. It leads the terminal's
    // session, and macOS then takes the child's side away from all who have it open.
#if defined(__APPLE__)
    [[nodiscard]] int terminal() const { return master_; }
#else
    [[nodiscard]] int terminal() const { return slave_; }
#endif

    [[nodiscard]] const std::string& output() const { return output_; }

    void type(std::string_view keys) const {
        while (!keys.empty()) {
            const auto n = ::write(master_, keys.data(), keys.size());
            if (n <= 0) {
                return;
            }
            keys.remove_prefix(static_cast<std::size_t>(n));
        }
    }

    // The window's new size: the child gets its SIGWINCH.
    void resize(unsigned short rows, unsigned short cols) const {
        winsize ws{};
        ws.ws_row = rows;
        ws.ws_col = cols;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): ioctl(2)
        ::ioctl(master_, TIOCSWINSZ, &ws);
    }

    void signal(int sig) const { ::kill(pid_, sig); }

    // Closes the terminal under the child: it gets a SIGHUP, and its reads end.
    void hang_up() {
        ::close(std::exchange(slave_, -1));
        ::close(std::exchange(master_, -1));
    }

    // Reads what the child wrote, waiting for some; false when none came in time.
    bool read_more(std::chrono::milliseconds timeout) {
        const auto had = output_.size();
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (output_.size() == had && pump(deadline)) {
        }
        return output_.size() > had;
    }

    // Reads until `needle` shows up after `from` (an offset into output()), or the timeout.
    bool wait_for(std::string_view needle,
                  std::chrono::milliseconds timeout = std::chrono::seconds{10},
                  std::size_t from = 0) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (output_.find(needle, from) == std::string::npos) {
            if (!pump(deadline)) {
                return false;
            }
        }
        return true;
    }

    // Waits until the child's line editor has the tty in raw mode (echo off), reading its output
    // meanwhile. Keys typed before that are lost: entering raw mode flushes pending input.
    bool wait_raw(std::chrono::milliseconds timeout = std::chrono::seconds{10}) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            termios t{};
            if (::tcgetattr(slave_, &t) != 0) {
                return false;
            }
            if ((t.c_lflag & ECHO) == 0) {
                return true;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
            pump(std::chrono::steady_clock::now() + std::chrono::milliseconds{10});
        }
    }

    // Waits for the child to exit; its exit code, 128 + signal when killed, -1 on timeout.
    int wait_exit(std::chrono::milliseconds timeout = std::chrono::seconds{10}) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            int status = 0;
            const auto r = ::waitpid(pid_, &status, WNOHANG);
            if (r == pid_) {
                reaped_ = true;
                // All it left behind, up to a silence: one read takes 4 KiB, and the last words
                // stand at the end.
                constexpr int kSilenceMs = 50;
                for (pollfd p{.fd = master_, .events = POLLIN, .revents = 0};
                     ::poll(&p, 1, kSilenceMs) > 0 && take();) {
                }
                return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            }
            pump(std::chrono::steady_clock::now() + std::chrono::milliseconds{20});
        }
        return -1;
    }

private:
    // One poll + read of the master; false once the deadline passed or the child hung up.
    bool pump(std::chrono::steady_clock::time_point deadline) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            return false;
        }
        pollfd p{.fd = master_, .events = POLLIN, .revents = 0};
        if (::poll(&p, 1, static_cast<int>(left.count())) <= 0) {
            return std::chrono::steady_clock::now() < deadline;
        }
        return take();
    }

    // One read of the master; false when the child hung up.
    bool take() {
        std::array<char, 4096> buf{};
        const auto n = ::read(master_, buf.data(), buf.size());
        if (n <= 0) {
            return false;
        }
        output_.append(buf.data(), static_cast<std::size_t>(n));
        return true;
    }

    int master_ = -1;
    int slave_ = -1;
    pid_t pid_ = -1;
    bool reaped_ = false;
    std::string output_;
};

} // namespace lol::ui::test
