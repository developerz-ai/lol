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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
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
constexpr std::string_view kGoesOn = "←";

constexpr std::string_view kUpKey = "\x1b[A";
constexpr std::string_view kDownKey = "\x1b[B";

std::string rule(std::size_t cols) {
    return text::repeat("─", cols);
}

V operator+(V rows, const V& under) {
    rows.insert(rows.end(), under.begin(), under.end());
    return rows;
}

// `print N` prints N lines, `count …` how many bytes it was sent, `ask` has questions wait on the
// screen until Enter, `clear` goes on in another session; anything else prints none. The lines of
// `elsewhere` are sent(), but for `esc`, which is done with there.
class Obeys final : public ReplHandler {
public:
    explicit Obeys(Screen& screen, int elsewhere = -1, bool been_here = false)
        : screen_(screen), elsewhere_(elsewhere), been_here_(been_here) {}

    [[nodiscard]] std::optional<std::string> sent() override {
        std::string line;
        for (char c = 0; ::read(elsewhere_, &c, 1) == 1 && c != '\n';) {
            line += c == '|' ? '\n' : c;
        }
        if (line == "esc") {
            interrupt();
        }
        return line == "esc" ? std::nullopt : std::optional{line};
    }

    void submit(Input input) override {
        constexpr std::string_view kPrint = "print ";
        V lines;
        asks_ = input.text == "ask";
        leaves_ = input.text == "clear";
        if (input.sent) {
            lines.emplace_back("[sent]");
        }
        if (input.text.starts_with("count")) {
            lines.push_back(std::format("{} bytes", input.text.size()));
        } else if (input.text.starts_with(kPrint)) {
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

    // A second look would bring them twice.
    [[nodiscard]] std::vector<std::vector<Pastes::Piece>> earlier() override {
        if (!been_here_) {
            return {};
        }
        std::string log;
        for (int i = 10; i < 30; ++i) {
            log += std::format("row {}\n", i); // 7 bytes
        }
        return {{{.text = std::format("look {}", ++looks_)}},
                {{.text = "one"}}, // entered again in this process: there once
                {{.text = "count "}, {.text = std::move(log), .pasted = true}, {.text = " x"}},
                {{.text = "/goal two\nlines"}}};
    }

    [[nodiscard]] bool busy() const override { return true; }

    [[nodiscard]] bool pick(PicksKey key) override {
        if (asks_) {
            say({std::format("[pick {}]", static_cast<int>(key))});
        }
        return std::exchange(asks_, asks_ && key != PicksKey::enter);
    }

    [[nodiscard]] bool leaving() const override { return leaves_; }

    [[nodiscard]] bool woken() const { return woken_; }

    void say(const V& lines) {
        if (!screen_.print(lines)) {
            std::_Exit(6);
        }
    }

private:
    Screen& screen_;
    int elsewhere_;
    bool been_here_; // an earlier lol left lines
    bool asks_ = false;
    bool leaves_ = false;
    int looks_ = 0;
    std::atomic<bool> woken_{false};
};

struct Stop {
    bool late = false; // its SIGCONT is only handled once the editor went on: another thread has it
    int when = -1;     // stops when this can be read, whatever stands on the prompt
};

// lol's own loop around the prompt, without a session.
int repl_child(const CompletionSource& offers,
               Stop how = {},
               int elsewhere = -1,
               bool been_here = false) {
    sigset_t wakes{};
    sigemptyset(&wakes);
    sigaddset(&wakes, SIGCONT);
    if (how.late) {
        ::pthread_sigmask(SIG_BLOCK, &wakes, nullptr); // for the threads to come, too
    }
    auto guard = TerminalGuard::install(STDIN_FILENO);
    const auto quiet = RawMode::quiet(STDIN_FILENO);
    FdSink out{STDOUT_FILENO};
    if (!guard || !quiet) {
        return 10;
    }
    Screen screen{out, {.size = terminal_size(STDIN_FILENO).value_or(Size{}), .style = Style{}}};
    screen.set_frame({"status"});
    if (!screen.open()) {
        return 11;
    }
    Obeys handler{screen, elsewhere, been_here};
    Pastes pastes;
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
    do {
        auto repl =
            Repl::create(screen, handler, pastes, {.color = false, .typed = {}, .wake = elsewhere});
        if (!repl) {
            return 12;
        }
        (*repl)->set_completions(offers);
        if (!(*repl)->run()) {
            return 13;
        }
    } while (handler.leaving());
    return 0;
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
        ::_exit(repl_child({}, how));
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
    Window(unsigned short rows, unsigned short cols, CompletionSource offers = {})
        : Window(rows, cols, [=] { return repl_child(offers); }) {}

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
    Window window{16, 60, {.agents = {"feature", "model", "planx"}}};
    REQUIRE(window.child().ok());
    REQUIRE(window.shows({rule(60), "❯", rule(60), "status"}));
    window.type("@\t");
    const V open{rule(60), "❯ @", " 1 @feature", " 2 @model", " 3 @planx", rule(60), "status"};
    REQUIRE(window.shows(open));
    window.type("\x1b"); // closes it
    REQUIRE(window.shows({rule(60), "❯ @", rule(60), "status"}));
    window.type("\t");
    REQUIRE(window.shows(open));
    window.type("\t\r"); // the first one is picked
    REQUIRE(window.shows({rule(60), "❯ @feature", rule(60), "status"}));
    window.type("\r");
    CHECK(window.shows({"", "❯ @feature", rule(60), "❯", rule(60), "status"}));
}

TEST_CASE("ui repl: a window that changes size leaves Tab's menu open", "[ui][pty]") {
    Window window{16, 60, {.agents = {"feature", "model", "planx"}}};
    REQUIRE(window.shows({rule(60), "❯", rule(60), "status"}));
    window.type("print 3\r@\t");
    const auto live = [](std::size_t cols) {
        return V{"", "❯ print 3", "line 1", "line 2", "line 3"} +
               V{rule(cols), "❯ @", " 1 @feature", " 2 @model", " 3 @planx", rule(cols), "status"};
    };
    REQUIRE(window.shows(live(60)));
    window.resize(12, 40);
    CHECK(window.shows(live(40)));
    window.resize(16, 60);
    CHECK(window.shows(live(60)));
    window.type("\t\r"); // and it still picks
    CHECK(window.shows(V{"", "❯ print 3", "line 1", "line 2", "line 3"} +
                       V{rule(60), "❯ @feature", rule(60), "status"}));
}

TEST_CASE("ui repl: more completions than the menu holds never leave its rows", "[ui][pty]") {
    V agents;
    for (int i = 10; i < 30; ++i) {
        agents.push_back(std::format("c{}", i));
    }
    Window window{16, 60, {.agents = agents}};
    REQUIRE(window.shows({rule(60), "❯", rule(60), "status"}));
    window.type("@\t");
    const V open{rule(60),
                 "❯ @c",
                 " 1 @c10   4 @c13   7 @c16",
                 " 2 @c11   5 @c14   8 @c17",
                 " 3 @c12   6 @c15   9 @c18",
                 "(more: type on)",
                 rule(60),
                 "status"};
    REQUIRE(window.shows(open));
    window.type("\x1b[6~"); // page down: no list of them all through the screen
    REQUIRE(window.shows({rule(60), "❯ @c", rule(60), "status"}));
    window.type("\t\x1bOP2\r"); // F1 neither; `2` picks the second
    CHECK(window.shows({"", "❯ @c11", rule(60), "❯", rule(60), "status"}));
}

namespace {

CompletionSource some_commands() {
    return {.commands = {{.name = "goal", .takes = "<goal>", .does = "until it is done"},
                         {.name = "model", .takes = "[name]", .does = "pick the model"},
                         {.name = "effort",
                          .takes = "[level]",
                          .does = "how much it thinks",
                          .words = {{.word = "auto", .means = "the default"},
                                    {.word = "high", .means = "the most", .now = true}}},
                         {.name = "compact", .takes = "", .does = "shorten it now"},
                         {.name = "autocompact", .takes = "[N%]", .does = "or by itself"}}};
}

const std::string kGoal = "/goal <goal>       until it is done";
const std::string kModel = "/model [name]      pick the model";
const std::string kEffort = "/effort [level]    how much it thinks";
const std::string kCompact = "/compact           shorten it now";
const std::string kAuto = "/autocompact [N%]  or by itself";

V live(std::string_view input, const V& under) {
    return V{rule(60), "❯" + std::string{input.empty() ? "" : " "} + std::string{input}, rule(60)} +
           under;
}

} // namespace

TEST_CASE("ui repl: a command being typed shows what fits, in the status line's place",
          "[ui][pty]") {
    Window window{16, 60, some_commands()};
    REQUIRE(window.shows(live("", {"status"})));
    window.type("/");
    REQUIRE(window.shows(live(
        "/", {" ▸ " + kGoal, "   " + kModel, "   " + kEffort, "   " + kCompact, "   " + kAuto})));
    window.type("co");
    REQUIRE(window.shows(live("/co", {" ▸ " + kCompact, "   " + kAuto})));
    window.type("\x1b[B\x1b[B"); // down, and no further
    REQUIRE(window.shows(live("/co", {"   " + kCompact, " ▸ " + kAuto})));
    window.type("x");
    REQUIRE(window.shows(live("/cox", {"status"}))); // nothing fits
    window.type("\x7f");
    REQUIRE(window.shows(live("/co", {" ▸ " + kCompact, "   " + kAuto})));
    window.type("\x1b"); // Esc clears the text
    REQUIRE(window.shows(live("", {"status"})));
    // Text that streams in above moves it along; a narrower window lays it out anew.
    window.type("print 2\r/e");
    const V said{"", "❯ print 2", "line 1", "line 2"};
    REQUIRE(window.shows(said + live("/e", {" ▸ " + kEffort, "   " + kModel})));
    window.type("\x0f"); // a row more in the frame behind it
    window.type("\x7f\x7f");
    CHECK(window.shows(said + live("", {"status", "agent"})));
}

TEST_CASE("ui repl: Tab puts the marked command on the prompt, Enter runs it", "[ui][pty]") {
    Window window{20, 60, some_commands()};
    REQUIRE(window.shows(live("", {"status"})));
    window.type("/mo\t");
    REQUIRE(window.shows(live("/model", {"status"})));
    window.type("glm\r"); // behind the blank Tab left
    V said{"", "❯ /model glm"};
    REQUIRE(window.shows(said + live("", {"status"})));
    window.type("/co\x1b[B\r"); // the second one
    said = said + V{"", "❯ /autocompact"};
    REQUIRE(window.shows(said + live("", {"status"})));
    window.type("/go\r"); // one that needs a goal waits for it
    REQUIRE(window.shows(said + live("/goal", {"status"})));
    window.type("fix it\r");
    said = said + V{"", "❯ /goal fix it"};
    REQUIRE(window.shows(said + live("", {"status"})));
    window.type("/goal\r/compact\r/nosuch\r"); // in full, or unknown: sent as it is
    said = said + V{"", "❯ /goal", "", "❯ /compact", "", "❯ /nosuch"};
    REQUIRE(window.shows(said + live("", {"status"})));
    // The history has what ran, not what was typed of it.
    window.type("\x1b[A\x1b[A\x1b[A\x1b[A\x1b[A");
    CHECK(window.shows(said + live("/autocompact", {"status"})));
}

TEST_CASE("ui repl: a command's words show after the blank, what holds now marked", "[ui][pty]") {
    Window window{16, 60, some_commands()};
    REQUIRE(window.shows(live("", {"status"})));
    window.type("/effort ");
    const V words{"     auto  the default", " ▸ ✓ high  the most"};
    REQUIRE(window.shows(live("/effort", words)));
    window.type("\x1b[A\t");
    REQUIRE(window.shows(live("/effort auto", {" ▸   auto  the default"})));
    window.type("\r");
    REQUIRE(window.shows(V{"", "❯ /effort auto"} + live("", {"status"})));
    window.type("/effort h\r");
    CHECK(window.shows(V{"", "❯ /effort auto", "", "❯ /effort high"} + live("", {"status"})));
}

TEST_CASE("ui repl: a command from the history or a paste opens no list, but for Tab",
          "[ui][pty]") {
    Window window{16, 60, some_commands()};
    REQUIRE(window.shows(live("", {"status"})));
    window.type("one\r/compact\r");
    const V said{"", "❯ one", "", "❯ /compact"};
    REQUIRE(window.shows(said + live("", {"status"})));
    window.type(kUpKey);
    REQUIRE(window.shows(said + live("/compact", {"status"})));
    window.type(kUpKey); // and on, through it
    REQUIRE(window.shows(said + live("one", {"status"})));
    window.type("\x1b[B\t");
    const V fitting{" ▸ " + kCompact, "   " + kAuto};
    REQUIRE(window.shows(said + live("/compact", fitting)));
    window.type("\x1b");
    REQUIRE(window.shows(said + live("", {"status"})));
    window.type("\x1b[200~/co\x1b[201~");
    REQUIRE(window.shows(said + live("/co", {"status"})));
    window.type("m"); // typed on
    REQUIRE(window.shows(said + live("/com", fitting)));
    window.type("\x12" // Ctrl-R has the rows
                "com");
    REQUIRE(window.shows(said + V{rule(60), "history search❯ com", "1. /compact", "", rule(60)} +
                         V{"status"}));
    window.type("\r");
    CHECK(window.shows(said + live("/compact", {"status"})));
}

TEST_CASE("ui repl: in a window too low for the list its keys do what they do without it",
          "[ui][pty]") {
    Window window{4, 60, some_commands()}; // the rules and the prompt take it
    REQUIRE(window.shows(live("", {})));
    window.type("one\r");
    const V said{"", "❯ one"};
    REQUIRE(window.shows(said + live("", {})));
    window.type("/mo\t\r"); // sent as it is
    REQUIRE(window.shows(said + V{"", "❯ /mo"} + live("", {})));
    window.type("/mo");
    REQUIRE(window.shows(said + V{"", "❯ /mo"} + live("/mo", {})));
    window.type("\x1b[A\x1b[A"); // the history's
    REQUIRE(window.shows(said + V{"", "❯ /mo"} + live("one", {})));
}

TEST_CASE("ui repl: Enter on `/` alone takes the marked one, and no history is lost", "[ui][pty]") {
    Window window{16, 60, some_commands()};
    REQUIRE(window.shows(live("", {"status"})));
    window.type("one\r/\x1b[B\r");
    const V said{"", "❯ one", "", "❯ /model"};
    REQUIRE(window.shows(said + live("", {"status"})));
    window.type("\x1b[A\x1b[A");
    CHECK(window.shows(said + live("one", {"status"})));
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

TEST_CASE("ui repl: up and down walk what was sent, and back to the draft", "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type(kUpKey); // nothing was sent yet: nothing happens
    window.type("one\r");
    const V one{"", "❯ one"};
    REQUIRE(window.shows(one + prompt({"❯"})));
    window.type("two\r");
    const auto sent = one + V{"", "❯ two"};
    REQUIRE(window.shows(sent + prompt({"❯"})));

    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ two"})));
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ one"})));
    window.type(kUpKey); // the oldest: it stays
    CHECK(window.shows(sent + prompt({"❯ one"})));
    window.type(kDownKey);
    CHECK(window.shows(sent + prompt({"❯ two"})));
    window.type(kDownKey);
    CHECK(window.shows(sent + prompt({"❯"})));

    // A draft of two lines (Ctrl-J): up moves in it first, and it comes back as it was.
    window.type("a draft\nof two");
    const V draft{"❯ a draft", "  of two"};
    REQUIRE(window.shows(sent + prompt(draft)));
    window.type(kUpKey);
    window.type("X");
    REQUIRE(window.shows(sent + prompt({"❯ a drafXt", "  of two"})));
    window.type("\x7f");
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ two"})));
    window.type(kDownKey);
    CHECK(window.shows(sent + prompt(draft)));
    window.type(kDownKey); // past the newest there is nothing
    CHECK(window.shows(sent + prompt(draft)));
    window.type("\r");
    const auto all = sent + V{"", "❯ a draft", "  of two"};
    REQUIRE(window.shows(all + prompt({"❯"})));

    // It comes back whole, and the way on to older ones is one key.
    window.type(kUpKey);
    CHECK(window.shows(all + prompt(draft)));
    window.type(kUpKey);
    CHECK(window.shows(all + prompt({"❯ two"})));
    window.type(kDownKey);
    window.type("!"); // at the end of the last row
    CHECK(window.shows(all + prompt({"❯ a draft", "  of two!"})));
}

TEST_CASE("ui repl: an older line that is changed leaves the draft as it was", "[ui][pty]") {
    Window window{20, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one\r");
    window.type("two\r");
    const V sent{"", "❯ one", "", "❯ two"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("draft");
    window.type(kUpKey);
    window.type("!");
    REQUIRE(window.shows(sent + prompt({"❯ two!"})));
    window.type(kUpKey);
    window.type("?");
    REQUIRE(window.shows(sent + prompt({"❯ one?"})));
    window.type(kDownKey); // each line as it was left
    CHECK(window.shows(sent + prompt({"❯ two!"})));
    window.type(kDownKey);
    CHECK(window.shows(sent + prompt({"❯ draft"})));
    // A draft that Ctrl-Z took back a step is that one from here on.
    window.type("s\x1a");
    window.type(kUpKey);
    window.type(kDownKey);
    CHECK(window.shows(sent + prompt({"❯ draft"})));

    // Esc leaves the older line, not the draft; on the draft it clears.
    window.type(kUpKey);
    window.type("!");
    REQUIRE(window.shows(sent + prompt({"❯ two!!"})));
    window.type("\x1b");
    CHECK(window.shows(sent + prompt({"❯ draft"})));
    window.type(kUpKey);
    window.type(kUpKey);
    window.type("\r"); // sent as changed
    const auto all = sent + V{"", "❯ one?"};
    REQUIRE(window.shows(all + prompt({"❯"})));

    // For that prompt only: the history has what was entered.
    window.type(kUpKey);
    CHECK(window.shows(all + prompt({"❯ one?"})));
    window.type(kUpKey);
    CHECK(window.shows(all + prompt({"❯ two"})));
    window.type(kUpKey);
    CHECK(window.shows(all + prompt({"❯ one"})));
    window.type("\x1b");
    CHECK(window.shows(all + prompt({"❯"})));
}

TEST_CASE("ui repl: a draft that reads like the line before: each step shows another",
          "[ui][pty]") {
    Window window{20, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one\r");
    window.type("two\r");
    const V sent{"", "❯ one", "", "❯ two"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("two");
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ one"})));
    window.type(kDownKey);
    CHECK(window.shows(sent + prompt({"❯ two"})));
    window.type(kDownKey); // the draft
    window.type("!");
    CHECK(window.shows(sent + prompt({"❯ two!"})));
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ two"})));
    window.type(kDownKey);
    CHECK(window.shows(sent + prompt({"❯ two!"})));
}

TEST_CASE("ui repl: up goes on into the lines of earlier lols", "[ui][pty]") {
    Window window{20, 60, [] { return repl_child({}, {}, -1, true); }};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one\r");
    const V sent{"", "❯ one"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("draft");
    window.type(kUpKey); // they come below what is being edited, and move nothing
    CHECK(window.shows(sent + prompt({"❯ one"})));
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ look 1"})));
    window.type(kUpKey);
    const std::string mark = "❯ count [pasted\u00a0#1:\u00a020\u00a0lines] x";
    CHECK(window.shows(sent + prompt({mark})));
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ /goal two", "  lines"})));
    window.type(kUpKey); // the oldest
    CHECK(window.shows(sent + prompt({"❯ /goal two", "  lines"})));
    for (int i = 0; i < 4; ++i) {
        window.type(kDownKey);
        window.type(kDownKey); // the one with two rows takes two
    }
    CHECK(window.shows(sent + prompt({"❯ draft"})));

    // It is sent whole, and found by Ctrl-R.
    window.type("\x1b"); // a search begins with the word at the cursor
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("\x12");
    window.type("count");
    REQUIRE(window.shows(sent + prompt({"history search❯ count", "3. " + mark.substr(4), ""})));
    window.type("\r\r");
    const auto counted = sent + V{"", mark, "172 bytes"};
    REQUIRE(window.shows(counted + prompt({"❯"})));

    // The next session of the process has them already.
    window.type("clear\r");
    const auto all = counted + V{"", "❯ clear"};
    REQUIRE(window.shows(all + prompt({"❯"})));
    window.type(kUpKey);
    window.type(kUpKey);
    window.type(kUpKey);
    window.type(kUpKey);
    CHECK(window.shows(all + prompt({"❯ look 1"})));
    window.type(kUpKey);
    CHECK(window.shows(all + prompt({"❯ /goal two", "  lines"})));
}

TEST_CASE("ui repl: up and down move over the rows of a wrapped line first", "[ui][pty]") {
    Window window{12, 20};
    const auto prompt = [](const V& input) { return V{rule(20)} + input + V{rule(20), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one\r");
    const V sent{"", "❯ one"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("abcdefghijklmnopqrst");
    const auto first = "❯ abcdefghijklmnop" + std::string{kGoesOn};
    REQUIRE(window.shows(sent + prompt({first, "  qrst"})));
    window.type(kUpKey);
    window.type("\x7f"); // `d`, over the end of the second row
    REQUIRE(window.shows(sent + prompt({"❯ abcefghijklmnopq" + std::string{kGoesOn}, "  rst"})));
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ one"})));
    window.type(kDownKey);
    CHECK(window.shows(sent + prompt({"❯ abcefghijklmnopq" + std::string{kGoesOn}, "  rst"})));
}

TEST_CASE("ui repl: a key in a long prompt draws its own row and no other", "[ui][pty]") {
    // Failure first: for each key all rows were written, from the first one down, and seen to be.
    Window window{12, 20};
    const auto prompt = [](const V& input) { return V{rule(20)} + input + V{rule(20), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    const std::string goes_on{kGoesOn};
    const V above{"❯ abcdefghijklmnop" + goes_on, "  qrstuvwxyzabcdef" + goes_on};
    window.type("abcdefghijklmnopqrstuvwxyzabcdefgh");
    REQUIRE(window.shows(prompt(above + V{"  gh"})));

    const auto before = window.child().output().size();
    window.type("i");
    REQUIRE(window.shows(prompt(above + V{"  ghi"})));
    const auto last = window.child().output().substr(before);
    INFO(last);
    CHECK(last.find("abc") == std::string::npos);
    CHECK(last.find("\x1b[1A") == std::string::npos); // it stays in its row

    // One in the middle moves what follows: from its row on, and the terminal shows it at once.
    window.type(std::string{kUpKey} + "X");
    REQUIRE(window.shows(prompt({above[0], "  qrsXtuvwxyzabcde" + goes_on, "  fghi"})));
    const auto& all = window.child().output();
    const auto middle =
        all.substr(all.rfind("\x1b[?2026h")); // the letter's; the arrow has one, too
    INFO(middle);
    CHECK(middle.find("abcdefghijklmnop") == std::string::npos);
    CHECK(middle.find("qrsX") < middle.find("fghi"));
    const auto end = middle.find("\x1b[?2026l");
    REQUIRE(end != std::string::npos);
    CHECK(middle.find("fghi") < end);
}

TEST_CASE("ui repl: whatever is typed where, the rows are those of the text", "[ui][pty]") {
    // What stands on the screen against a model of it, after each burst of random keys.
    constexpr std::size_t kCols = 20;
    constexpr std::size_t kTextCols = 16; // the prompt, the mark at the end, and the cursor's cell
    Window window{30, kCols};
    std::string text;
    std::size_t at = 0;
    std::uint32_t dice = GENERATE(1U, 2U, 3U);
    const auto roll = [&dice](std::uint32_t sides) {
        dice = dice * 1664525U + 1013904223U;
        return (dice >> 16U) % sides;
    };
    const auto shown = [&text] {
        V rows{rule(kCols)};
        std::size_t from = 0;
        do {
            const auto end = std::min(text.find('\n', from), text.size());
            const auto here = std::min(from + kTextCols, end);
            const bool goes_on = here < end;
            auto row = (from == 0 ? "❯ " : "  ") + text.substr(from, here - from);
            row.erase(row.find_last_not_of(' ') + 1);
            rows.push_back(goes_on ? (from == 0 ? "❯ " : "  ") + text.substr(from, here - from) +
                                         std::string{kGoesOn}
                                   : row);
            from = goes_on ? here : here + 1;
        } while (from <= text.size());
        return rows + V{rule(kCols), "status"};
    };
    REQUIRE(window.shows(shown()));
    for (int burst = 0; burst < 60; ++burst) {
        std::string keys;
        for (auto count = 1 + roll(6); count > 0; --count) {
            switch (roll(10)) {
            case 0:
                if (at > 0) {
                    keys += "\x1b[D";
                    --at;
                }
                break;
            case 1:
                if (at < text.size()) {
                    keys += "\x1b[C";
                    ++at;
                }
                break;
            case 2:
                if (at > 0) {
                    keys += '\x7f';
                    text.erase(--at, 1);
                }
                break;
            case 3:
                if (at < text.size()) {
                    keys += "\x1b[3~";
                    text.erase(at, 1);
                }
                break;
            default:
                const auto letter = static_cast<char>('a' + roll(26));
                keys += letter;
                text.insert(at++, 1, letter);
            }
        }
        window.type(keys);
        INFO("burst " << burst << ", text " << text << ", cursor at " << at);
        REQUIRE(window.shows(shown()));
    }
}

TEST_CASE("ui repl: the history has a message once, and a long paste as its mark", "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one\r");
    window.type("two\r");
    window.type("two\r");
    window.type("y\r"); // an answer of one letter is none to send again
    const V sent{"", "❯ one", "", "❯ two", "", "❯ two", "", "❯ y"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ two"})));
    window.type(kUpKey);
    CHECK(window.shows(sent + prompt({"❯ one"})));
    window.type("\x1b");
    REQUIRE(window.shows(sent + prompt({"❯"})));

    std::string log;
    for (int i = 10; i < 30; ++i) {
        log += std::format("row {}\n", i); // 7 bytes
    }
    window.type("count " + std::string{kPasteStart} + log + std::string{kPasteEnd});
    // The spaces in a mark are no-break ones.
    const std::string mark = "❯ count [pasted\u00a0#1:\u00a020\u00a0lines]";
    REQUIRE(window.shows(sent + prompt({mark})));
    window.type("\r");
    // `count`, the 140 bytes of the paste, and around it the lines `<pasted #1>`, `</pasted #1>`.
    const auto counted = sent + V{"", mark, "170 bytes"};
    REQUIRE(window.shows(counted + prompt({"❯"})));
    window.type(kUpKey);
    REQUIRE(window.shows(counted + prompt({mark})));
    window.type(" x\r");
    const auto twice = counted + V{"", mark + " x", "172 bytes"};
    REQUIRE(window.shows(twice + prompt({"❯"})));

    // The next session of the process goes on with it, marks and all.
    window.type("clear\r");
    REQUIRE(window.shows(twice + V{"", "❯ clear"} + prompt({"❯"})));
    window.type(kUpKey);
    CHECK(window.shows(twice + V{"", "❯ clear"} + prompt({"❯ clear"})));
    window.type(kUpKey);
    CHECK(window.shows(twice + V{"", "❯ clear"} + prompt({mark + " x"})));
}

TEST_CASE("ui repl: Ctrl-R finds what was sent and gives its rows back", "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("fix it\r");
    window.type("ship it\r");
    const V sent{"", "❯ fix it", "", "❯ ship it"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("\x12it");
    REQUIRE(window.shows(sent + prompt({"history search❯ it", "1. ship it", ""})));
    window.type("\x12");
    REQUIRE(window.shows(sent + prompt({"history search❯ it", "2. fix it", ""})));
    window.type("\r"); // takes it, sends nothing
    REQUIRE(window.shows(sent + prompt({"❯ fix it"})));
    window.type("\x12zzz\x1b"); // Esc leaves the search, with what stood there before it
    CHECK(window.shows(sent + prompt({"❯ fix it"})));
}

TEST_CASE("ui repl: Ctrl-R searches for what is typed after it, and takes no other line",
          "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("fix it\r");
    window.type("ship it\r");
    const V sent{"", "❯ fix it", "", "❯ ship it"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("a draft"); // whose last word nobody looks for
    window.type("\x12");
    REQUIRE(window.shows(sent + prompt({"history search❯", "1. ship it", ""})));
    window.type("fix");
    REQUIRE(window.shows(sent + prompt({"history search❯ fix", "2. fix it", ""})));
    window.type("es");
    REQUIRE(window.shows(sent + prompt({"history search❯ fixes", "no match", ""})));
    window.type("\r");
    CHECK(window.shows(sent + prompt({"❯ a draft"})));
}

TEST_CASE("ui repl: a key that nobody bound does nothing", "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    // Ctrl-V, Ctrl-Q, Ctrl-X, Ctrl-\, Ctrl-], Ctrl-^ and Ctrl-Space
    using namespace std::string_view_literals;
    constexpr auto kUnbound = "\x16\x11\x18\x1c\x1d\x1e\0"sv;
    window.type(kUnbound);
    window.type("\r"); // the prompt is as empty as it looks
    window.type("cou" + std::string{kUnbound} + "nt");
    REQUIRE(window.shows(prompt({"❯ count"})));
    window.type("\r");
    const V sent{"", "❯ count", "5 bytes"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("\x12" + std::string{kUnbound} + "c\x01\x05\x17\x0b\x0f\x14\nou\x1bOPn"); // Ctrl-R
    REQUIRE(window.shows(sent + prompt({"history search❯ coun", "1. count", ""})));
    window.type("\r");
    CHECK(window.shows(sent + prompt({"❯ count"})));
}

TEST_CASE("ui repl: in the history search Ctrl-U clears and Ctrl-L draws it again", "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("fix it\r");
    window.type("ship it\r");
    const V sent{"", "❯ fix it", "", "❯ ship it"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("\x12"
                "fix");
    REQUIRE(window.shows(sent + prompt({"history search❯ fix", "2. fix it", ""})));
    window.type("\x0c");
    window.type("\x15");
    REQUIRE(window.shows(sent + prompt({"history search❯", "1. ship it", ""})));
    window.type("\x7f"); // nothing of what was cleared comes back
    window.type("it");
    REQUIRE(window.shows(sent + prompt({"history search❯ it", "1. ship it", ""})));
    window.type("\x0c");
    window.type("\x12");
    REQUIRE(window.shows(sent + prompt({"history search❯ it", "2. fix it", ""})));
    window.type("\r");
    CHECK(window.shows(sent + prompt({"❯ fix it"})));
}

TEST_CASE("ui repl: a second Esc right behind the first is the same Esc", "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("\x1b\x1b"); // Alt-Esc is this, too
    REQUIRE(window.shows(V{"[interrupt]"} + prompt({"❯"})));
    window.type("\x1b\x1bhi"); // and the key behind it is no part of it
    const V stopped{"[interrupt]", "[interrupt]"};
    REQUIRE(window.shows(stopped + prompt({"❯ hi"})));
    window.type("\x1b[27;3;27~"); // Alt-Esc of a terminal that tells it apart
    REQUIRE(window.shows(stopped + prompt({"❯"})));
}

TEST_CASE("ui repl: Alt with a key, and an arrow that comes in two pieces, are what they were",
          "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one two three\x1b"
                "bX"); // Alt-b: a word back
    REQUIRE(window.shows(prompt({"❯ one twoX three"})));
    window.type(
        "\x1b"
        "d\x1b"
        "d\x1b\rlast"); // Alt-d twice: the blank and the word are gone; Alt-Enter: a new line
    REQUIRE(window.shows(prompt({"❯ one twoX", "  last"})));
    window.type(
        "\x1b\x1b[AY"); // Alt-↑ as macOS sends it, to the start: no Esc, which would clear it
    REQUIRE(window.shows(prompt({"❯ Yone twoX", "  last"})));
    for (const auto& [start, rest] : {std::pair{"\x1b[", "Ca"},       // →
                                      std::pair{"\x1b\x1b[", "Bb"},   // Alt-↓: to the end
                                      std::pair{"\x1b[1;", "5Hc"}}) { // Ctrl-Home: to the start
        window.type(start);
        std::this_thread::sleep_for(80ms); // a slow line
        window.type(rest);
    }
    CHECK(window.shows(prompt({"❯ cYoane twoX", "  lastb"})));
}

TEST_CASE("ui repl: a draft that Ctrl-C cleared is a Ctrl-Z away, as after Esc", "[ui][pty]") {
    const auto* const clears = GENERATE("\x1b", "\x03", "\x07"); // Esc, Ctrl-C, Ctrl-G
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one\r");
    const V sent{"", "❯ one"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("a draft");
    window.type(clears);
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type("\x1a");
    REQUIRE(window.shows(sent + prompt({"❯ a draft"})));
    window.type(kUpKey);
    REQUIRE(window.shows(sent + prompt({"❯ one"})));
    window.type(clears); // an older line gives way to the draft
    CHECK(window.shows(sent + prompt({"❯ a draft"})));
}

TEST_CASE("ui repl: a picture of several code points is one character on the prompt", "[ui][pty]") {
    Window window{12, 40};
    const auto prompt = [](const V& input) { return V{rule(40)} + input + V{rule(40), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("⚠️👍🏽👩‍💻");
    REQUIRE(window.shows(prompt({"❯ ⚠️👍🏽👩‍💻"})));
    window.type("\x1b[Dx"); // ←
    REQUIRE(window.shows(prompt({"❯ ⚠️👍🏽x👩‍💻"})));
    window.type("\x7f\x7f");
    CHECK(window.shows(prompt({"❯ ⚠️👩‍💻"})));
}

TEST_CASE("ui repl: Shift-Enter makes a new line in both ways terminals send it", "[ui][pty]") {
    Window window{12, 40};
    const auto prompt = [](const V& input) { return V{rule(40)} + input + V{rule(40), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one\x1b[27;2;13~two");
    REQUIRE(window.shows(prompt({"❯ one", "  two"})));
    window.type("\x1b[13;2uthree");
    CHECK(window.shows(prompt({"❯ one", "  two", "  three"})));
}

TEST_CASE("ui repl: the arrows are the questions' while some are on the screen", "[ui][pty]") {
    Window window{16, 60};
    const auto prompt = [](const V& input) { return V{rule(60)} + input + V{rule(60), "status"}; };
    REQUIRE(window.shows(prompt({"❯"})));
    window.type("one\r");
    window.type("ask\r");
    const V sent{"", "❯ one", "", "❯ ask"};
    REQUIRE(window.shows(sent + prompt({"❯"})));
    window.type(kUpKey);
    window.type(kDownKey);
    const auto picked = sent + V{"[pick 0]", "[pick 1]"};
    REQUIRE(window.shows(picked + prompt({"❯"})));
    window.type("\r"); // answered
    const auto answered = picked + V{"[pick 4]"};
    REQUIRE(window.shows(answered + prompt({"❯"})));
    window.type(kUpKey);
    CHECK(window.shows(answered + prompt({"❯ ask"})));
}

TEST_CASE("ui repl: a slow terminal's answer is no key, and takes none away", "[ui][pty]") {
    Window window{12, 30};
    REQUIRE(window.shows({rule(30), "❯", rule(30), "status"}));
    window.hold_answers();
    window.resize(12, 40);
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

namespace {

// A prompt that takes lines from a pipe, too.
struct Linked {
    std::array<int, 2> pipe{-1, -1};
    bool piped = ::pipe(pipe.data()) == 0;
    Window window;

    explicit Linked(const CompletionSource& offers = {}, const char* term = nullptr)
        : window(16, 60, [this, offers, term] {
            ::close(pipe[1]);
            if (term != nullptr) {
                ::setenv("TERM", term, 1); // NOLINT(concurrency-mt-unsafe): one thread
            }
            return repl_child(offers, {}, pipe[0]);
        }) {}

    ~Linked() {
        ::close(pipe[0]);
        ::close(pipe[1]);
    }

    Linked(const Linked&) = delete;
    Linked& operator=(const Linked&) = delete;
    Linked(Linked&&) = delete;
    Linked& operator=(Linked&&) = delete;

    void send(std::string_view line) const {
        const auto bytes = std::string{line} + "\n";
        CHECK(::write(pipe[1], bytes.data(), bytes.size()) == std::ssize(bytes));
    }
};

V under_rule(const V& input) {
    return V{rule(60)} + input + V{rule(60), "status"};
}

} // namespace

TEST_CASE("ui repl: a line sent from elsewhere leaves the draft and its cursor", "[ui][pty]") {
    Linked linked;
    auto& window = linked.window;
    REQUIRE(window.shows(under_rule({"❯"})));
    window.type("ab cd\x1b[D\x1b[D");
    REQUIRE(window.shows(under_rule({"❯ ab cd"})));
    linked.send("print 1");
    const V sent{"", "❯ print 1", "[sent]", "line 1"};
    REQUIRE(window.shows(sent + under_rule({"❯ ab cd"})));
    linked.send("esc"); // nothing to submit: the editor never stopped
    const auto stopped = sent + V{"[interrupt]"};
    REQUIRE(window.shows(stopped + under_rule({"❯ ab cd"})));
    window.type("X");
    REQUIRE(window.shows(stopped + under_rule({"❯ ab Xcd"})));
    window.type("\r");
    const auto both = stopped + V{"", "❯ ab Xcd"};
    REQUIRE(window.shows(both + under_rule({"❯"})));
    window.type("\x1b[A\x1b[A"); // it is in the history, as if typed
    CHECK(window.shows(both + under_rule({"❯ print 1"})));
}

TEST_CASE("ui repl: a line sent while an older line is on the prompt leaves the draft too",
          "[ui][pty]") {
    Linked linked;
    auto& window = linked.window;
    REQUIRE(window.shows(under_rule({"❯"})));
    window.type("one\r");
    window.type("draft");
    window.type("\x1b[A!");
    const V one{"", "❯ one"};
    REQUIRE(window.shows(one + under_rule({"❯ one!"})));
    linked.send("print 1");
    const auto sent = one + V{"", "❯ print 1", "[sent]", "line 1"};
    REQUIRE(window.shows(sent + under_rule({"❯ one!"})));
    window.type("\x1b[B");
    CHECK(window.shows(sent + under_rule({"❯ draft"})));
}

TEST_CASE("ui repl: a line sent while a menu is open, or a search, closes only that", "[ui][pty]") {
    Linked linked{{.commands = {{.name = "feature"}, {.name = "fix"}}, .agents = {"one", "oat"}}};
    auto& window = linked.window;
    REQUIRE(window.shows(under_rule({"❯"})));
    window.type("see @o\t");
    REQUIRE(window.shows(under_rule({"❯ see @o", " 1 @one", " 2 @oat"})));
    linked.send("first");
    const V first{"", "❯ first", "[sent]"};
    REQUIRE(window.shows(first + under_rule({"❯ see @o"})));
    window.type(" \x12"
                "fir");
    REQUIRE(window.shows(first + under_rule({"history search❯ fir", "1. first", ""})));
    linked.send("second");
    const auto both = first + V{"", "❯ second", "[sent]"};
    REQUIRE(window.shows(both + under_rule({"❯ see @o"})));
    window.type("\x15/f"); // Ctrl-U, and a command: its list is no menu, and stays
    const V list{rule(60), "❯ /f", rule(60), " ▸ /feature", "   /fix"};
    REQUIRE(window.shows(both + list));
    linked.send("third");
    CHECK(window.shows(both + V{"", "❯ third", "[sent]"} + list));
}

TEST_CASE("ui repl: what is sent may end the prompt, and the next one has the draft", "[ui][pty]") {
    Linked linked;
    auto& window = linked.window;
    window.type("draft");
    REQUIRE(window.shows(under_rule({"❯ draft"})));
    linked.send("clear");
    const V cleared{"", "❯ clear", "[sent]"};
    REQUIRE(window.shows(cleared + under_rule({"❯ draft"})));
    window.type("!");
    REQUIRE(window.shows(cleared + under_rule({"❯ draft!"})));
    linked.send("on"); // or the next prompt is one to leave, too
    linked.send("/exit");
    CHECK(window.child().wait_exit() == 0);
}

TEST_CASE("ui repl: a long line that is sent shows as its mark and is read whole", "[ui][pty]") {
    Linked linked{{.commands = {{.name = "goal"}}}};
    auto& window = linked.window;
    linked.send("count|b|c|d"); // four lines
    const V counted{"", "❯ [pasted\u00a0#1:\u00a04\u00a0lines]", "[sent]", "11 bytes"};
    REQUIRE(window.shows(counted + under_rule({"❯"})));
    linked.send("/goal count|b|c|d"); // a command stays one
    CHECK(window.shows(counted +
                       V{"", "❯ /goal [pasted\u00a0#2:\u00a04\u00a0lines]", "[sent]", "11 bytes"} +
                       under_rule({"❯"})));
    linked.send(""); // nothing, as Enter on an empty prompt
    linked.send("print 1");
    CHECK(window.child().wait_for("line 1"));
}

TEST_CASE("ui repl: without the line editor a line can be sent, too", "[ui][pty]") {
    Linked linked{{}, "dumb"};
    auto& child = linked.window.child();
    REQUIRE(child.wait_for("❯"));
    linked.send("esc");
    REQUIRE(child.wait_for("[interrupt]"));
    linked.send("print 1");
    REQUIRE(child.wait_for("line 1"));
    linked.window.type("print 2\n");
    REQUIRE(child.wait_for("line 2"));
    linked.send("/exit");
    CHECK(child.wait_exit() == 0);
}
