#include "lol/ui/repl.hpp"
#include "lol/ui/terminal.hpp"

#include "support/temp_dir.hpp"
#include "support/ui_fakes.hpp"
#include "ui_pty.hpp"
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <clocale>
#include <csignal>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace lol::ui;
using V = std::vector<std::string>;

TEST_CASE("ui repl: lines that look like commands but are not stay prompts", "[ui]") {
    const V agents{"engine"};
    CHECK(classify("", agents) == Input{Input::Kind::prompt, "", "", ""});
    CHECK(classify("/usr/bin is odd", agents).kind == Input::Kind::prompt); // a path, not a command
    CHECK(classify("/ spaced", agents).kind == Input::Kind::prompt);
    CHECK(classify("!", agents).kind == Input::Kind::prompt);
    CHECK(classify("@stranger do it", agents).kind == Input::Kind::prompt); // not a live agent
    CHECK(classify("@engine", agents).kind == Input::Kind::prompt);         // mail needs a message
}

TEST_CASE("ui repl: classify commands, shell, mail and prompts", "[ui]") {
    const V agents{"engine", "worker:src/net"};
    CHECK(classify("/feature add a pricing page ", agents) ==
          Input{Input::Kind::command, "feature", "add a pricing page", ""});
    CHECK(classify("  /exit", agents) == Input{Input::Kind::command, "exit", "", ""});
    CHECK(classify("!git status", agents) == Input{Input::Kind::shell, "", "git status", ""});
    CHECK(classify("@worker:src/net use the pool", agents) ==
          Input{Input::Kind::mention, "worker:src/net", "use the pool", ""});
    CHECK(classify("@src/x.cpp explain this", agents) ==
          Input{Input::Kind::prompt, "", "@src/x.cpp explain this", ""});
    CHECK(classify("    def f():\n        return 1\n", agents).text ==
          "    def f():\n        return 1");
    CHECK(classify("fix the flaky test\n", agents) ==
          Input{Input::Kind::prompt, "", "fix the flaky test", ""});
}

TEST_CASE("ui repl: a name that is offered is a command, whatever is in it", "[ui]") {
    const std::vector<Command> known{{.name = "release.v2"}, {.name = "prüfen"}};
    CHECK(classify("/release.v2 now", {}, known) ==
          Input{Input::Kind::command, "release.v2", "now", ""});
    CHECK(classify("/prüfen", {}, known) == Input{Input::Kind::command, "prüfen", "", ""});
    CHECK(classify("/typo", {}, known).kind == Input::Kind::command); // to be told so
    for (const std::string_view text :
         {"/src/main.cpp crashes", "/release.v3 is out", "/release.v2x", "/", "/ release.v2"}) {
        INFO(text);
        CHECK(classify(text, {}, known) == Input{Input::Kind::prompt, "", std::string{text}, ""});
    }
}

TEST_CASE("ui repl: completion of a missing directory offers nothing", "[ui]") {
    CompletionSource source;
    source.root = "/nonexistent/lol-ui-test";
    CHECK(complete("look at @src/", source).empty());
    CHECK(complete("plain words", source).empty());
}

TEST_CASE("ui repl: completion for @agents and @paths; commands have their list", "[ui]") {
    const lol::test::TempDir dir;
    test::touch(dir.path(), "src/lol/ui/repl.cpp");
    test::touch(dir.path(), "src/main.cpp");
    test::touch(dir.path(), ".hidden");
    test::touch(dir.path(), "README.md");
    const CompletionSource source{
        .commands = {{.name = "feature"}}, .agents = {"engine", "src-worker"}, .root = dir.path()};
    using C = std::vector<Completion>;
    CHECK(complete("/f", source).empty());
    CHECK(complete("/feature @src-", source) == C{{"@src-worker ", "@src-worker", 5}});
    CHECK(complete("@s", source) == C{{"@src-worker ", "@src-worker", 2}, {"@src/", "src/", 2}});
    CHECK(complete("see @src/", source) ==
          C{{"@src/lol/", "lol/", 5}, {"@src/main.cpp", "main.cpp", 5}});
    CHECK(complete("@", source).size() == 4); // two agents, README.md, src/ (no dotfiles)
    CHECK(complete("@.h", source) == C{{"@.hidden", ".hidden", 3}});
    // `@READ me.txt` would attach another file, or none: a path ends at the space.
    test::touch(dir.path(), "READ me.txt");
    CHECK(complete("@READ", source) == C{{"@README.md", "README.md", 5}});
}

namespace {

// The app side of the REPL in the pty child: every event is printed into the scrollback, the
// queue count into the frame.
class EchoHandler final : public ReplHandler {
public:
    explicit EchoHandler(Screen& screen) : screen_(screen) {}

    void submit(Input input) override {
        ++submitted_;
        const auto kind =
            input.kind == Input::Kind::command ? "command " + input.name : std::string{"prompt"};
        say(std::format("[queued {}: {} {}]", submitted_, kind, input.text));
        queue_.push_back(input.kind == Input::Kind::command ? "/" + input.name + " " + input.text
                                                            : input.text);
        show_queue();
    }

    [[nodiscard]] std::optional<std::string> recall() override {
        if (queue_.empty()) {
            return std::nullopt;
        }
        auto back = std::move(queue_.back());
        queue_.pop_back();
        say(std::format("[recall {}]", back));
        show_queue();
        return back;
    }

    void interrupt() override { say("[interrupt]"); }

    void key(ReplKey key) override { say(std::format("[key {}]", static_cast<int>(key))); }

    [[nodiscard]] bool busy() const override { return true; }

private:
    void show_queue() {
        screen_.set_frame({std::format(" queued: {}", queue_.size())});
        if (!screen_.paint_now()) {
            std::_Exit(6); // the screen failed: end the child so the parent sees it
        }
    }

    void say(const std::string& text) {
        const V line{text};
        if (!screen_.print(line)) {
            std::_Exit(6);
        }
    }

    Screen& screen_;
    int submitted_ = 0;
    std::vector<std::string> queue_;
};

} // namespace

TEST_CASE("ui repl: nobody writes between the editor's last redraw and the end of its row",
          "[ui][pty]") {
    struct Case {
        long key;
        Repl::KeyAction action;
        std::string_view input;
        std::string_view drawn; // the editor's next redraw
        bool last;
    };

    using enum Repl::KeyAction;
    static constexpr std::array kCases{
        Case{13, pass, "hi", "hi", true},
        Case{13, pass, "hi\\", "hi\n", false}, // Enter as a line break
        Case{13, enter, "/fe", "/fe", true},
        Case{3, pass, "hi", "", false}, // Ctrl-C clears it and stays, as Esc does
        Case{7, pass, "hi", "", false}, // so does Ctrl-G
        Case{7, pass, "", "", true},
        Case{3, quit, "", "", true},
        Case{4, pass, "", "", true}, // Ctrl-D
        Case{4, pass, "hi", "hi", false},
        Case{27, pass, "hi", "", false}, // Esc clears it and stays
        Case{'x', pass, "hi", "hix", false},
    };
    // In a process of its own, as isocline's state is the process's.
    test::PtyChild child{24, 60, [] {
                             test::VtSink sink{24, 60};
                             Screen screen{sink, {.size = {.rows = 24, .cols = 60}, .style = {}}};
                             EchoHandler handler{screen};
                             Pastes pastes;
                             auto repl = Repl::create(screen, handler, pastes, {.color = false});
                             if (!repl || !screen.open()) {
                                 return 100;
                             }
                             int nth = 0;
                             for (const auto& c : kCases) {
                                 ++nth;
                                 if (!screen.begin_input()) {
                                     return 100;
                                 }
                                 (*repl)->after_key(c.key, c.action, c.input);
                                 if ((*repl)->on_draw(c.drawn, 1) == 0) {
                                     return 100;
                                 }
                                 (*repl)->on_drawn(1, {.row = 0, .col = 2});
                                 const auto writes = sink.writes();
                                 const V line{"a line"};
                                 const bool waits = screen.print(line) && sink.writes() == writes;
                                 if (waits != c.last || !screen.end_input() ||
                                     sink.writes() == writes) {
                                     return nth;
                                 }
                             }
                             return 0;
                         }};
    REQUIRE(child.ok());
    CHECK(child.wait_exit() == 0); // else the case that failed, from 1
}

// On macOS setlocale() on one thread and fork() on another, as a session forks to look at the
// repository, can each wait for a lock the other holds: that start hangs for good.
TEST_CASE("ui repl: the line editor leaves the locale alone", "[ui][pty]") {
    test::PtyChild child{24, 60, [] {
                             // NOLINTBEGIN(concurrency-mt-unsafe): the forked child has one thread
                             ::setenv("LC_ALL", "en_US.UTF-8", 1);
                             if (std::setlocale(LC_ALL, "") == nullptr) { // not on this machine
                                 ::setenv("LC_ALL", "C.UTF-8", 1);
                             }
                             static_cast<void>(std::setlocale(LC_ALL, "C"));
                             test::VtSink sink{24, 60};
                             Screen screen{sink, {.size = {.rows = 24, .cols = 60}, .style = {}}};
                             EchoHandler handler{screen};
                             Pastes pastes;
                             if (!Repl::create(screen, handler, pastes, {.color = false})) {
                                 return 100;
                             }
                             return std::string_view{std::setlocale(LC_ALL, nullptr)} == "C" ? 0
                                                                                             : 1;
                             // NOLINTEND(concurrency-mt-unsafe)
                         }};
    REQUIRE(child.ok());
    CHECK(child.wait_exit() == 0);
}

// ThreadSanitizer, up to GCC 14, runs the handler of a signal that comes in a read only once the
// read is back: with one that began anew lol lived on, and kept the terminal, until the next key.
TEST_CASE("ui repl: a signal that ends lol ends its wait for a key", "[ui][pty]") {
    for (const int sig : {SIGTERM, SIGHUP, SIGINT, SIGQUIT}) {
        INFO("signal " << sig);
        test::PtyChild child{
            24, 60, [sig] {
                // What comes after the editor's own handler: nothing here, so the wait's end shows.
                if (::signal(sig, [](int) {}) == SIG_ERR) {
                    return 100;
                }
                test::VtSink sink{24, 60};
                Screen screen{sink, {.size = {.rows = 24, .cols = 60}, .style = {}}};
                EchoHandler handler{screen};
                Pastes pastes;
                const auto repl = Repl::create(screen, handler, pastes, {.color = false});
                FdSink out{STDOUT_FILENO};
                if (!repl || !out.write("ready")) {
                    return 100;
                }
                char key = 0;
                return ::read(STDIN_FILENO, &key, 1) < 0 && errno == EINTR ? 0 : 1;
            }};
        REQUIRE(child.ok());
        REQUIRE(child.wait_for("ready"));
        int end = -1;
        for (int tries = 0; end == -1 && tries < 100; ++tries) {
            child.signal(sig); // again, as the first may come before the read has begun
            end = child.wait_exit(std::chrono::milliseconds{50});
        }
        CHECK(end == 0);
    }
}

TEST_CASE("ui repl: typing while busy queues; Esc interrupts; keys reach the app; Ctrl-C ×2 quits",
          "[ui][pty][slow]") {
    test::PtyChild child{
        24, 100, [&] {
            FdSink out{STDOUT_FILENO};
            Screen screen{out,
                          {.size = terminal_size(STDIN_FILENO).value_or(Size{}), .style = Style{}}};
            if (!screen.open()) {
                return 10;
            }
            EchoHandler handler{screen};
            Pastes pastes;
            auto repl = Repl::create(screen, handler, pastes, {.color = false});
            if (!repl) {
                return 11;
            }
            if (Repl::create(screen, handler, pastes, {}).has_value()) {
                return 12; // isocline is process-wide: a second prompt must be refused
            }
            (*repl)->set_completions({.commands = {{.name = "feature"}, {.name = "planx"}}});
            (*repl)->remember("from\tthe shell"); // the editor cannot show a tab: its mark can
            // Nor a line this long: its name stays in front of the mark, so it is a command still.
            (*repl)->remember("/feature " + std::string(1000, 'x'));
            if (!(*repl)->run()) {
                return 13;
            }
            const V bye{"[bye]"};
            return screen.print(bye) && screen.close() ? 0 : 14;
        }};
    REQUIRE(child.ok());
    // On a miss, show what the child's terminal got.
    const auto seen = [&](std::string_view needle,
                          std::chrono::milliseconds timeout = std::chrono::seconds{10},
                          std::size_t from = 0) {
        const bool found = child.wait_for(needle, timeout, from);
        if (!found) {
            UNSCOPED_INFO("no `" << needle << "` in:\n" << test::visible(child.output()));
        }
        return found;
    };
    REQUIRE(child.wait_raw());

    child.type("hello\r");
    REQUIRE(seen("[queued 1: prompt hello]"));
    REQUIRE(seen("queued: 1"));
    REQUIRE(child.wait_raw()); // the next prompt is up

    // A lone Esc is told from an escape sequence by a pause; give the editor that pause.
    const auto esc = [&] {
        child.type("\x1b");
        std::this_thread::sleep_for(std::chrono::milliseconds{400});
    };
    esc(); // Esc on an empty prompt while busy
    REQUIRE(seen("[interrupt]"));

    child.type("\x0f");
    REQUIRE(seen("[key 0]"));
    child.type("\x14");
    REQUIRE(seen("[key 1]"));
    child.type("\x13");
    REQUIRE(seen("[key 2]"));
    // ↑ on an empty prompt takes the queued "hello" back onto the prompt, to edit and resend.
    child.type("\x1b[A");
    REQUIRE(seen("[recall hello]"));
    // Of a row that changed only the columns that did are written: the row as it then stands.
    test::Vt terminal{24, 100};
    terminal.feed(child.output());
    for (auto read = child.output().size();
         !terminal.seen().contains("queued: 0") && child.read_more(std::chrono::seconds{10});
         read = child.output().size()) {
        terminal.feed(std::string_view{child.output()}.substr(read));
    }
    REQUIRE(terminal.seen().contains("queued: 0"));
    child.type(" again\r");
    REQUIRE(seen("[queued 2: prompt hello again]"));
    REQUIRE(child.wait_raw());
    child.type("\x1b[A");
    REQUIRE(seen("[recall hello again]"));
    esc(); // Esc on text clears it, no interrupt
    // Nothing is queued any more: ↑ walks what was entered, from the newest.
    child.type("\x1b[A\x1b[A\r");
    REQUIRE(seen("[queued 3: prompt hello]"));
    REQUIRE(child.wait_raw());
    child.type("\x1b[A"); // it is queued, so it is taken back first
    REQUIRE(seen("[recall hello]", std::chrono::seconds{10}, child.output().find("[queued 3")));
    child.type("\x1b[A\x1b[A"); // `hello again`, then the long command
    REQUIRE(seen("❯ /feature [pasted\u00a0#2:\u00a01000\u00a0characters]"));
    child.type("\x1b[A\r"); // what the shell gave, whole behind its mark
    REQUIRE(seen("[queued 4: prompt from    the shell]"));
    REQUIRE(child.wait_raw());

    child.type("/fe\t");
    child.type("add tests\r");
    REQUIRE(seen("[queued 5: command feature add tests]"));
    REQUIRE(child.wait_raw());

    // F1 opens no help of the editor's own, Ctrl-L wipes nothing: neither draws rows the screen
    // does not know of. Then a line still goes through.
    const auto keys = child.output().size();
    child.type("\x1bOP");
    child.type("\x0c");
    child.type("after keys\r");
    REQUIRE(seen("[queued 6: prompt after keys]", std::chrono::seconds{10}, keys));
    REQUIRE(child.wait_raw());
    CHECK_FALSE(child.output().substr(keys).contains("Navigation:"));
    CHECK_FALSE(child.output().substr(keys).contains("\x1b[23A"));

    const auto mark = child.output().size();
    child.type("\r"); // Enter on an empty prompt does nothing
    child.type("abc");
    esc();              // Esc on text clears it, no interrupt
    child.type("\x03"); // Ctrl-C: interrupts (busy) and arms quit
    REQUIRE(seen("Ctrl-C again to quit", std::chrono::seconds{10}, mark));
    child.type("\x03");
    REQUIRE(seen("[bye]", std::chrono::seconds{10}, mark));
    CHECK(child.wait_exit() == 0);

    const auto after = child.output().substr(mark);
    CHECK(after.find("[queued 7") == std::string::npos);
    std::size_t interrupts = 0;
    for (auto at = after.find("[interrupt]"); at != std::string::npos;
         at = after.find("[interrupt]", at + 1)) {
        ++interrupts;
    }
    CHECK(interrupts == 1);
}
