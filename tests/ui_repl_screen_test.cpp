// The line editor and the Screen together on a real pseudo-terminal, with the test's terminal at
// its other end: what stands on the screen, whoever of the two drew it.
#include "lol/ui/repl.hpp"
#include "lol/ui/terminal.hpp"

#include "support/ui_fakes.hpp"
#include "ui_pty.hpp"
#include <poll.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::ui;
using namespace std::chrono_literals;
using V = std::vector<std::string>;

namespace {

// How the line editor ends a row that goes on in the next.
#if defined(__APPLE__)
constexpr std::string_view kGoesOn = "↵";
#else
constexpr std::string_view kGoesOn = "←";
#endif

std::string rule(std::size_t cols) {
    return text::repeat("─", cols);
}

V operator+(V rows, const V& under) {
    rows.insert(rows.end(), under.begin(), under.end());
    return rows;
}

// `print N` prints N lines, anything else none.
class Obeys final : public ReplHandler {
public:
    explicit Obeys(Screen& screen) : screen_(screen) {}

    void submit(Input input) override {
        constexpr std::string_view kPrint = "print ";
        V lines;
        if (input.text.starts_with(kPrint)) {
            for (int i = 1; i <= std::stoi(input.text.substr(kPrint.size())); ++i) {
                lines.push_back(std::format("line {}", i));
            }
        }
        say(lines);
    }

    void interrupt() override { say({"[interrupt]"}); }

    // Ctrl-O: a row more in the frame, with the prompt open. Ctrl-S and Ctrl-T: `kill -STOP` and
    // `kill -TSTP`.
    void key(ReplKey key) override {
        if (key != ReplKey::expand_tool) {
            ::kill(::getpid(), key == ReplKey::pulse ? SIGSTOP : SIGTSTP);
            woken_ = true;
            return;
        }
        screen_.set_frame({"status", "agent"});
    }

    [[nodiscard]] std::optional<std::string> recall() override { return std::nullopt; }

    [[nodiscard]] bool busy() const override { return true; }

    [[nodiscard]] bool woken() const { return woken_; }

    void say(const V& lines) {
        if (!screen_.print(lines)) {
            std::_Exit(6);
        }
    }

private:
    Screen& screen_;
    std::atomic<bool> woken_{false};
};

struct Stop {
    bool late = false; // its SIGCONT is only handled once the editor went on: another thread has it
    int when = -1;     // stops when this can be read, whatever stands on the prompt
};

// lol's own loop around the prompt, without a session.
int repl_child(const V& commands, bool asks_first, Stop how = {}) {
    sigset_t wakes{};
    sigemptyset(&wakes);
    sigaddset(&wakes, SIGCONT);
    if (how.late) {
        ::pthread_sigmask(SIG_BLOCK, &wakes, nullptr); // for the threads to come, too
    }
    auto guard = TerminalGuard::install(STDIN_FILENO);
    const auto quiet = RawMode::quiet(STDIN_FILENO);
    FdSink out{STDOUT_FILENO};
    if (!guard || !quiet || (asks_first && !ask_cursor(out))) {
        return 10;
    }
    Screen screen{out, {.size = terminal_size(STDIN_FILENO).value_or(Size{}), .style = Style{}}};
    screen.set_frame({"status"});
    if (!screen.open(asks_first ? std::nullopt : std::optional<std::size_t>{1})) {
        return 11;
    }
    Obeys handler{screen};
    Pastes pastes;
    auto repl = Repl::create(screen, handler, pastes, {.history = {}, .color = false});
    if (!repl) {
        return 12;
    }
    (*repl)->set_completions({.commands = commands});
    const std::jthread ticker{[&](const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            if (how.late && handler.woken()) {
                std::this_thread::sleep_for(100ms);
                ::pthread_sigmask(SIG_UNBLOCK, &wakes, nullptr);
#if defined(__APPLE__)
                // The one that came while all threads blocked it is the main thread's there, for
                // good: this one gets its own.
                ::pthread_kill(::pthread_self(), SIGCONT);
#endif
                how.late = false;
            }
            if (pollfd p{.fd = how.when, .events = POLLIN, .revents = 0}; ::poll(&p, 1, 0) > 0) {
                how.when = -1; // poll() skips it
                ::kill(::getpid(), SIGSTOP);
            }
            if (!screen.tick(std::chrono::steady_clock::now())) {
                std::_Exit(8);
            }
            std::this_thread::sleep_for(2ms);
        }
    }};
    return (*repl)->run() ? 0 : 13;
}

// A shell with job control and lol as its one job. When that stops it takes the terminal, as a
// shell does: its own group, its own mode, its own lines. Then it knows `fg`, `bg` and `clear`.
int shell_child(Stop how = {}) {
    termios mode{};
    if (::tcgetattr(STDIN_FILENO, &mode) != 0) {
        return 20;
    }
    const auto job = ::fork();
    if (job == 0) {
        ::setpgid(0, 0);
        while (::tcgetpgrp(STDIN_FILENO) != ::getpgrp()) {
            std::this_thread::sleep_for(1ms);
        }
        ::_exit(repl_child({}, false, how));
    }
    ::signal(SIGTTOU, SIG_IGN); // a shell may set the terminal from the background
    ::setpgid(job, job);
    ::tcsetpgrp(STDIN_FILENO, job);
    FdSink out{STDOUT_FILENO};
    for (;;) {
        int status = 0;
        if (::waitpid(job, &status, WUNTRACED) != job) {
            return 21;
        }
        if (!WIFSTOPPED(status)) {
            return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        }
        ::tcsetpgrp(STDIN_FILENO, ::getpgrp());
        ::tcsetattr(STDIN_FILENO, TCSADRAIN, &mode);
        std::string said = "\n[1]+  Stopped   lol\n";
        std::string typed;
        while (typed != "fg\n" && typed != "bg\n") {
            std::array<char, 64> buf{};
            if (!out.write(said + "$ ")) {
                return 22;
            }
            const auto n = ::read(STDIN_FILENO, buf.data(), buf.size());
            if (n <= 0) {
                return 23;
            }
            typed.assign(buf.data(), static_cast<std::size_t>(n));
            said = typed == "clear\n" ? "\x1b[1;1H\x1b[J" : "";
        }
        if (typed == "fg\n") {
            if (!out.write("lol\n")) {
                return 24;
            }
            ::tcsetpgrp(STDIN_FILENO, job);
        }
        ::kill(-job, SIGCONT);
    }
}

// The child's terminal: plays what it writes, and answers what it asks.
class Window {
public:
    Window(unsigned short rows, unsigned short cols, V commands = {}, bool asks_first = false)
        : Window(rows, cols, [=] { return repl_child(commands, asks_first); }) {}

    Window(unsigned short rows, unsigned short cols, const std::function<int()>& child)
        : vt_(rows, cols), child_(rows, cols, child) {}

    test::PtyChild& child() { return child_; }

    void type(std::string_view keys) const { child_.type(keys); }

    // Once the child has nothing more to say to the old size.
    void resize(unsigned short rows, unsigned short cols) {
        do {
            play();
        } while (child_.read_more(50ms));
        vt_.resize(rows, cols);
        child_.resize(rows, cols);
    }

    // Whether everything on the screen and scrolled off it, but for blank rows at its end, comes to
    // be this.
    [[nodiscard]] bool shows(const V& want) {
        const auto rows = [&] { return vt_.transcript(); };
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        for (play(); rows() != want; play()) {
            if (std::chrono::steady_clock::now() > deadline) {
                UNSCOPED_INFO("the screen:\n" << test::joined(rows()));
                return false;
            }
            child_.read_more(50ms);
        }
        return true;
    }

    // From now on it does not answer until told, and then right behind the keys `before`.
    void hold_answers() { held_ = true; }

    void answer(std::string_view before) {
        held_ = false;
        child_.type(std::string{before} + std::exchange(answers_, {}));
    }

    [[nodiscard]] bool asked() {
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        for (play(); answers_.empty() && std::chrono::steady_clock::now() < deadline; play()) {
            child_.read_more(50ms);
        }
        return !answers_.empty();
    }

private:
    void play() {
        vt_.feed(std::string_view{child_.output()}.substr(played_));
        played_ = child_.output().size();
        for (const auto row : vt_.take_asked()) {
            answers_ += std::format("\x1b[{};1R", row);
        }
        if (!held_ && !answers_.empty()) {
            child_.type(std::exchange(answers_, {}));
        }
    }

    test::Vt vt_;
    test::PtyChild child_;
    std::size_t played_ = 0;
    std::string answers_;
    bool held_ = false;
};

} // namespace

TEST_CASE("ui repl: Tab's menu stands over the status line and gives its rows back", "[ui][pty]") {
    Window window{16, 60, {"feature", "model", "planx"}};
    REQUIRE(window.child().ok());
    REQUIRE(window.shows({rule(60), "❯", rule(60), "status"}));
    window.type("/\t");
    const V open{rule(60), "❯ /", " 1 /feature", " 2 /model", " 3 /planx", rule(60), "status"};
    REQUIRE(window.shows(open));
    window.type("\x1b"); // closes it
    REQUIRE(window.shows({rule(60), "❯ /", rule(60), "status"}));
    window.type("\t");
    REQUIRE(window.shows(open));
    window.type("\t\r"); // the first one is picked
    REQUIRE(window.shows({rule(60), "❯ /feature", rule(60), "status"}));
    window.type("\r");
    CHECK(window.shows({"", "❯ /feature", rule(60), "❯", rule(60), "status"}));
}

TEST_CASE("ui repl: a window that changes size leaves Tab's menu open", "[ui][pty]") {
    Window window{16, 60, {"feature", "model", "planx"}};
    REQUIRE(window.shows({rule(60), "❯", rule(60), "status"}));
    window.type("print 3\r/\t");
    const auto live = [](std::size_t cols) {
        return V{"", "❯ print 3", "line 1", "line 2", "line 3"} +
               V{rule(cols), "❯ /", " 1 /feature", " 2 /model", " 3 /planx", rule(cols), "status"};
    };
    REQUIRE(window.shows(live(60)));
    window.resize(12, 40);
    CHECK(window.shows(live(40)));
    window.resize(16, 60);
    CHECK(window.shows(live(60)));
    window.type("\t\r"); // and it still picks
    CHECK(window.shows(V{"", "❯ print 3", "line 1", "line 2", "line 3"} +
                       V{rule(60), "❯ /feature", rule(60), "status"}));
}

TEST_CASE("ui repl: more completions than the menu holds never leave its rows", "[ui][pty]") {
    V commands;
    for (int i = 10; i < 30; ++i) {
        commands.push_back(std::format("c{}", i));
    }
    Window window{16, 60, commands};
    REQUIRE(window.shows({rule(60), "❯", rule(60), "status"}));
    window.type("/\t");
    const V open{rule(60),
                 "❯ /c",
                 " 1 /c10   4 /c13   7 /c16",
                 " 2 /c11   5 /c14   8 /c17",
                 " 3 /c12   6 /c15   9 /c18",
                 "(more: type on)",
                 rule(60),
                 "status"};
    REQUIRE(window.shows(open));
    window.type("\x1b[6~"); // page down: no list of them all through the screen
    REQUIRE(window.shows({rule(60), "❯ /c", rule(60), "status"}));
    window.type("\t\x1bOP2\r"); // F1 neither; `2` picks the second
    CHECK(window.shows({"", "❯ /c11", rule(60), "❯", rule(60), "status"}));
}

TEST_CASE("ui repl: an input longer than the window keeps to its rows", "[ui][pty]") {
    Window window{8, 20};
    REQUIRE(window.shows({rule(20), "❯", rule(20), "status"}));
    std::string letters;
    for (int i = 0; i < 7; ++i) { // seven rows of 16, the last one full
        letters += std::string(16, static_cast<char>('a' + i));
    }
    window.type(letters);
    const auto row = [](char c, bool last = false) {
        return "  " + std::string(16, c) + (last ? "" : std::string{kGoesOn});
    };
    REQUIRE(
        window.shows({rule(20), row('c'), row('d'), row('e'), row('f'), row('g', true), rule(20)}));
    window.type("\x1b[1;5H"); // Ctrl-Home
    REQUIRE(window.shows({rule(20),
                          "❯ " + std::string(16, 'a') + std::string{kGoesOn},
                          row('b'),
                          row('c'),
                          row('d'),
                          "  " + std::string(16, 'e'),
                          rule(20)}));
    window.type("\x1b"); // cleared: the status is back
    CHECK(window.shows({rule(20), "❯", rule(20), "status"}));
}

TEST_CASE("ui repl: the input is laid out for the new window at once", "[ui][pty]") {
    Window window{12, 40};
    REQUIRE(window.shows({rule(40), "❯", rule(40), "status"}));
    window.type("print 2\r");
    const V text{"", "❯ print 2", "line 1", "line 2"};
    REQUIRE(window.shows(text + V{rule(40), "❯", rule(40), "status"}));
    window.type("abcdefghijklmnopqrstuvwxyz\x1b[H"); // the cursor goes back to its start
    REQUIRE(window.shows(text + V{rule(40), "❯ abcdefghijklmnopqrstuvwxyz", rule(40), "status"}));
    window.resize(12, 20);
    CHECK(window.shows(text + V{rule(20),
                                "❯ abcdefghijklmnop" + std::string{kGoesOn},
                                "  qrstuvwxyz",
                                rule(20),
                                "status"}));
    window.resize(20, 40);
    CHECK(window.shows(text + V{rule(40), "❯ abcdefghijklmnopqrstuvwxyz", rule(40), "status"}));
    window.type("X"); // where the cursor was all along
    CHECK(window.shows(text + V{rule(40), "❯ Xabcdefghijklmnopqrstuvwxyz", rule(40), "status"}));
    window.type("\x0f"); // a row more in the frame, and the prompt is still where it was
    CHECK(window.shows(text +
                       V{rule(40), "❯ Xabcdefghijklmnopqrstuvwxyz", rule(40), "status", "agent"}));
}

TEST_CASE("ui repl: a slow terminal's answer is no key, and takes none away", "[ui][pty]") {
    Window window{12, 40, {}, /*asks_first=*/true};
    window.hold_answers();
    REQUIRE(window.shows({rule(40), "❯", rule(40), "status"})); // no answer needed for that
    REQUIRE(window.asked());
    window.type("hi");
    REQUIRE(window.shows({rule(40), "❯ hi", rule(40), "status"}));
    window.type("\x7f\x7f");
    REQUIRE(window.shows({rule(40), "❯", rule(40), "status"}));
    window.answer("\x1b"); // Esc, and the answer right behind it
    CHECK(window.shows({"[interrupt]", rule(40), "❯", rule(40), "status"}));
}

TEST_CASE("ui repl: a terminal that is gone ends the input, also with SIGHUP ignored",
          "[ui][pty]") {
    test::PtyChild child{12, 40, [] {
                             ::signal(SIGHUP, SIG_IGN); // as under nohup
                             FdSink out{STDOUT_FILENO};
                             Screen screen{out, {.size = {12, 40}, .style = Style{}}};
                             Obeys handler{screen};
                             Pastes pastes;
                             auto repl = Repl::create(screen, handler, pastes, {});
                             if (!repl) {
                                 return 12;
                             }
                             return (*repl)->run() ? 0 : 13;
                         }};
    REQUIRE(child.ok());
    REQUIRE(child.wait_for("❯"));
    child.hang_up();
    CHECK(child.wait_exit() == 0);
}

TEST_CASE("ui repl: after a stop and `fg` it draws under the shell's lines", "[ui][pty]") {
    const bool late = GENERATE(false, true);
    CAPTURE(late);
    Window window{20, 40, [late] { return shell_child({.late = late}); }};
    REQUIRE(window.child().ok());
    REQUIRE(window.shows({rule(40), "❯", rule(40), "status"}));
    window.type("print 1\r");
    const V text{"", "❯ print 1", "line 1"};
    REQUIRE(window.shows(text + V{rule(40), "❯", rule(40), "status"}));
    window.type("typed");
    REQUIRE(window.shows(text + V{rule(40), "❯ typed", rule(40), "status"}));
    window.type("\x13"); // stopped: the shell writes from the prompt on, as nobody told it more
    const V stopped = text + V{rule(40), "❯ typed", "[1]+  Stopped   lol" + rule(21)};
    REQUIRE(window.shows(stopped + V{"$ atus"}));
    window.type("fg\r");
    const V shell = stopped + V{"$ fgus", "lol"};
    CHECK(window.shows(shell + V{rule(40), "❯ typed", rule(40), "status"}));
    window.type("X"); // the keys are lol's again, one by one, and the terminal echoes none
    CHECK(window.shows(shell + V{rule(40), "❯ typedX", rule(40), "status"}));
    window.type("\x1b"); // alone, or it is Alt-P
    REQUIRE(window.shows(shell + V{rule(40), "❯", rule(40), "status"}));
    window.type("print 2\r");
    CHECK(window.shows(shell +
                       V{"", "❯ print 2", "line 1", "line 2", rule(40), "❯", rule(40), "status"}));
    window.type("\x04"); // and it ends as ever
    CHECK(window.child().wait_exit() == 0);
}

TEST_CASE("ui repl: a prompt nobody touched has its keys back after a stop", "[ui][pty]") {
    std::array<int, 2> stop{-1, -1};
    REQUIRE(::pipe(stop.data()) == 0);
    {
        Window window{20, 40, [&stop] { return shell_child({.when = stop[0]}); }};
        REQUIRE(window.shows({rule(40), "❯", rule(40), "status"}));
        REQUIRE(::write(stop[1], "x", 1) == 1);
        const V stopped{rule(40), "❯", "[1]+  Stopped   lol" + rule(21)};
        REQUIRE(window.shows(stopped + V{"$ atus"}));
        window.type("fg\r");
        const V shell = stopped + V{"$ fgus", "lol"};
        REQUIRE(window.shows(shell + V{rule(40), "❯", rule(40), "status"}));
        window.type("\x03"); // a key, no signal that ends it
        CHECK(window.shows(
            shell + V{"[interrupt]", "  Ctrl-C again to quit", rule(40), "❯", rule(40), "status"}));
    }
    ::close(stop[0]);
    ::close(stop[1]);
}

TEST_CASE("ui repl: `bg` leaves the terminal to the shell until `fg`", "[ui][pty]") {
    Window window{20, 40, [] { return shell_child(); }};
    REQUIRE(window.shows({rule(40), "❯", rule(40), "status"}));
    window.type("\x14"); // `kill -TSTP`, which the line editor catches first
    const V stopped{rule(40), "❯", "[1]+  Stopped   lol" + rule(21)};
    REQUIRE(window.shows(stopped + V{"$ atus"}));
    window.type("clear\r");
    REQUIRE(window.child().wait_for("\x1b[J$ "));
    window.type("bg\r"); // there it stops at once, as any program that needs the terminal
    REQUIRE(window.child().wait_for("bg\r\n\r\n[1]+  Stopped   lol\r\n$ "));
    window.type("fg\r");
    const V all = stopped + V{"$ clear", "$ bg", "", "[1]+  Stopped   lol", "$ fg", "lol"};
    CHECK(window.shows(all + V{rule(40), "❯", rule(40), "status"}));
}
