#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/keys.hpp"
#include "lol/ui/screen.hpp"

#include <termios.h>

#include <chrono>
#include <cstddef>
#include <expected>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The tty itself: size, raw mode, restoring it on every exit (RAII, atexit, fatal signals), and
// reading keys.
namespace lol::ui {

// Rows × columns of the terminal on `fd`; nullopt when it is not a terminal.
[[nodiscard]] std::optional<Size> terminal_size(int fd) noexcept;

// Writes to a file descriptor, whole buffers, retrying short writes and EINTR. A terminal that
// takes nothing (an ssh link that hangs, a stopped terminal program) holds lol up for a moment
// once, not for as long as it lasts: what it did not take waits here, a few MB of it, and a run
// goes on.
class FdSink final : public Sink {
public:
    explicit FdSink(int fd) noexcept;
    FdSink(const FdSink&) = delete;
    FdSink& operator=(const FdSink&) = delete;
    FdSink(FdSink&&) = delete;
    FdSink& operator=(FdSink&&) = delete;
    ~FdSink() override;

    [[nodiscard]] std::expected<void, Error> write(std::string_view bytes) override;
    [[nodiscard]] std::expected<bool, Error> caught_up() override;
    [[nodiscard]] std::expected<void, Error> catch_up() override;

    [[nodiscard]] std::optional<Size> size() const override { return terminal_size(fd_); }

    [[nodiscard]] std::size_t taken() const override; // as the TerminalGuard counts it

private:
    // How much of `bytes` was taken before nothing was for `patience_ms` (-1: waits for all).
    [[nodiscard]] std::expected<std::size_t, Error> put(std::string_view bytes, int patience_ms);
    [[nodiscard]] std::expected<void, Error> put_behind(int patience_ms);

    int fd_;
    // The same terminal, opened anew: a write to it never blocks, and the O_NONBLOCK that takes is
    // not shared with the program that started lol. -1: no terminal, every write waits.
    int own_ = -1;
    std::string behind_; // what the terminal did not take yet
};

// Raw input mode for the lifetime of the object: no echo, no line buffering, no signal keys
// (Ctrl-C arrives as a byte). Output processing stays on, so "\n" still returns the carriage.
class RawMode {
public:
    [[nodiscard]] static std::expected<RawMode, Error> enter(int fd);
    // Only no echo, no line buffering and no Ctrl-Z, for around the prompt: Ctrl-C still ends lol
    // there, and what the terminal answers never shows up on the screen. Keys typed meanwhile wait
    // as they are: Enter stays Enter, and Ctrl-S does not stop the output.
    [[nodiscard]] static std::expected<RawMode, Error> quiet(int fd);

    RawMode(const RawMode&) = delete;
    RawMode& operator=(const RawMode&) = delete;
    RawMode(RawMode&& other) noexcept;
    RawMode& operator=(RawMode&&) = delete;
    ~RawMode();

private:
    [[nodiscard]] static std::expected<RawMode, Error>
    change(int fd, tcflag_t input, tcflag_t local);

    RawMode(int fd, const termios& saved) noexcept : fd_(fd), saved_(saved) {}

    int fd_;
    termios saved_;
};

// While alive, a fatal signal (TERM, HUP, INT, QUIT, SEGV, BUS, FPE, ILL, ABRT) or exit() first
// puts the terminal back as it was when the guard was made: termios, cursor, colours, bracketed
// paste off. Input nobody read is dropped, or the shell would run the rest of a paste as commands;
// its destructor also waits for what is still coming in, a signal cannot.
// Then the signal does what it would have done.
// After a stop from outside (`kill -STOP`, `kill -TSTP`) the shell has the terminal, in the shell's
// own mode, until `fg`. The guard then puts lol's mode back and counts it (FdSink::taken), for the
// Screen to draw anew. Woken without the terminal (`bg`) lol stops again: it would draw over the
// shell's lines, and its keys would go to two programs.
// One guard per process; a second one fails with
// Code::busy. `fd` is the terminal's input, whose mode it keeps; the reset bytes go to `out` (`fd`
// when -1): with `lol </dev/tty` stdin is read-only.
class TerminalGuard {
public:
    [[nodiscard]] static std::expected<TerminalGuard, Error> install(int fd, int out = -1);

    TerminalGuard(const TerminalGuard&) = delete;
    TerminalGuard& operator=(const TerminalGuard&) = delete;
    TerminalGuard(TerminalGuard&& other) noexcept;
    TerminalGuard& operator=(TerminalGuard&&) = delete;
    // Restores the terminal and the previous signal handlers.
    ~TerminalGuard();

    // The window title lol pushed (`ESC[22;2t`) is on the terminal's stack, or was popped again: a
    // fatal signal pops it, or the tab keeps lol's last title.
    static void title_pushed(bool pushed) noexcept;
    // The terminal knows no escape codes (`TERM=dumb`): the guard there is puts back its mode, and
    // writes no reset bytes, which would show.
    static void no_escapes() noexcept;

private:
    TerminalGuard() noexcept = default;

    bool owner_ = true;
};

// While alive the line editor has the terminal in a raw mode that it sets itself: the one to go
// back to after a stop then, as a RawMode's is while that lives. It is worked out, never read from
// the terminal, which can be in the shell's mode by the time lol looks.
class EditorMode {
public:
    EditorMode() noexcept;
    EditorMode(const EditorMode&) = delete;
    EditorMode& operator=(const EditorMode&) = delete;
    EditorMode(EditorMode&&) = delete;
    EditorMode& operator=(EditorMode&&) = delete;
    ~EditorMode();

private:
    termios before_{};
};

// While alive, each of `fds` that was O_NONBLOCK is blocking (an editor would spin on EAGAIN);
// then it gets its flags back. The open file description is shared with the program that started
// lol, which may rely on O_NONBLOCK after lol exits. Best effort: FdSink waits either way.
class Blocking {
public:
    explicit Blocking(std::initializer_list<int> fds);
    Blocking(const Blocking&) = delete;
    Blocking& operator=(const Blocking&) = delete;
    Blocking(Blocking&&) = delete;
    Blocking& operator=(Blocking&&) = delete;
    ~Blocking();

private:
    std::vector<std::pair<int, int>> restore_; // fd, the flags it had
};

// Asks the terminal where the cursor is (DSR 6). Needs a RawMode, or it echoes its answer.
[[nodiscard]] std::expected<void, Error> ask_cursor(Sink& out);

// Has the terminal put marks around a paste (bracketed paste); the TerminalGuard ends that.
[[nodiscard]] std::expected<void, Error> mark_pastes(Sink& out);

struct CursorAnswer {
    std::optional<std::size_t> row; // 1-based; nullopt when no answer came in time
    std::string typed;              // what else came in meanwhile: the user's, a few KB at most
};

// What it answered on `in`, waiting for it until `deadline` at most: some terminals never answer.
// One that came in time is taken even past the deadline.
[[nodiscard]] std::expected<CursorAnswer, Error>
cursor_row(int in, std::chrono::steady_clock::time_point deadline);

// Waits up to `timeout` for input on `fd` and decodes what arrived; empty on timeout. A paste is
// read to its end. `typed` counts as read already, and is taken.
[[nodiscard]] std::expected<std::vector<Key>, Error>
read_keys(int fd, std::chrono::milliseconds timeout, std::string typed = {});

// Keys from the tty, in raw mode for as long as it lives.
class TtyKeys final : public KeySource {
public:
    TtyKeys(int fd, RawMode raw, std::string typed) noexcept
        : fd_(fd), raw_(std::move(raw)), typed_(std::move(typed)) {}

    // `typed`: what was read from the terminal before; it comes first.
    [[nodiscard]] static std::expected<std::unique_ptr<TtyKeys>, Error>
    open(int fd, std::string typed = {});

    [[nodiscard]] std::expected<std::vector<Key>, Error>
    read(std::chrono::milliseconds timeout) override {
        return read_keys(fd_, timeout, std::exchange(typed_, {}));
    }

private:
    int fd_;
    RawMode raw_;
    std::string typed_;
};

} // namespace lol::ui
