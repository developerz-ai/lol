// Pasting into the REPL: a paste is text until Enter, arrives whole, and leaves the terminal as it
// was. A terminal without bracketed paste loses nothing either.
#include "support/anthropic_sse.hpp"
#include "support/repl.hpp"
#include <signal.h> // NOLINT(modernize-deprecated-headers): kill(2)

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";
constexpr std::string_view kOn = "\x1b[?2004h";
constexpr std::string_view kOff = "\x1b[?2004l";

std::string paste(std::string_view text) {
    return "\x1b[200~" + std::string{text} + "\x1b[201~";
}

// As a terminal sends it: a line break in a paste is a CR.
std::string numbered(int lines, std::string_view line_break) {
    std::string out;
    for (int i = 1; i <= lines; ++i) {
        out += std::format("{}line {} äö\tend", i == 1 ? "" : line_break, i);
    }
    return out;
}

// `text` as it stands inside a JSON string.
std::string in_json(std::string_view text) {
    const auto quoted = json_quote(text);
    return quoted.substr(1, quoted.size() - 2);
}

ScriptedModel answers(int runs) {
    ScriptedModel model{kModel};
    std::vector<ScriptedModel::Turn> turns;
    for (int i = 1; i <= runs; ++i) {
        turns.push_back({Say{report(std::format("answer {}", i))}});
    }
    model.main(std::move(turns));
    model.judge({ScriptedModel::met()});
    return model;
}

// The first request lol sent holds all of `text`: no line break in it was an Enter, which would
// have sent what came before it alone.
bool sent_as_one(const Repl& repl, std::string_view text) {
    const auto asked = repl.asked();
    return !asked.empty() && asked.front().contains(in_json(text));
}

// The start mark of a paste in two halves, as a slow line brings it. The pause is what is tested:
// longer than lol once waited for the rest of a key (300 ms), shorter than the 1 s it waits now.
// Whether a busy machine kept it under that is known once lol has read both halves; if not, it
// begins again on an empty prompt.
void begin_slow_paste(Repl& repl) {
    using Clock = std::chrono::steady_clock;
    for (int tries = 0; tries < 10; ++tries) {
        const auto began = Clock::now();
        repl.press_alone("\x1b[20");
        std::this_thread::sleep_for(400ms);
        repl.press_alone("0~");
        if (Clock::now() - began < 1s) {
            return;
        }
        repl.press_alone("\x1b[201~");      // if lol took it for a paste, that ends here
        std::this_thread::sleep_for(100ms); // what comes right behind an end mark is pasted too
        repl.press_alone("\x15");           // Ctrl-U: if not, "0~" was typed
    }
    FAIL("this machine is too busy: no pause of 400 ms stayed under 1 s");
}

} // namespace

TEST_CASE("e2e: a pasted block waits on the prompt with its line breaks until Enter", "[e2e]") {
    Repl repl{answers(1)};
    repl.start();
    CHECK(repl.out().contains(kOn));
    repl.press("why does this fail? ");
    repl.press(paste("Traceback:\r  File \"a.py\", line 1\r/clear\r!touch pwned\r\x03\x1b[A\x04"
                     "E\r\x1b[31mlast\x1b[0m\r"));
    CHECK(repl.shows(
        "[pasted\u00A0#1:\u00A06\u00A0lines]")); // more than three: the words stay in sight
    CHECK(repl.asked().empty());
    repl.press(" <- here\r"); // typed right behind it
    REQUIRE(repl.done());
    // The agent is told which of it was pasted.
    CHECK(sent_as_one(repl,
                      "why does this fail?\n<pasted #1>\nTraceback:\n  File \"a.py\", line 1\n"
                      "/clear\n!touch pwned\nE\nlast\n</pasted #1>\n<- here"));
    CHECK_FALSE(std::filesystem::exists(repl.root() / "pwned"));
    CHECK(repl.quit());
    REQUIRE(repl.out().contains(kOff));
    CHECK(repl.out().rfind(kOff) > repl.out().rfind(kOn));
}

TEST_CASE("e2e: a thousand pasted lines show as one mark and are sent whole", "[e2e]") {
    Repl repl{answers(1)};
    repl.start();
    repl.press("explain " + paste(numbered(1000, "\r\n")) + "\r"); // Enter in the same write
    REQUIRE(repl.done());
    CHECK(repl.since().contains("[pasted #1: 1000 lines]"));
    CHECK_FALSE(repl.since().contains("line 500 "));
    CHECK(repl.asked_with(in_json("explain\n<pasted #1>\n" + numbered(1000, "\n"))) > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a long paste that starts with a path or a command is neither", "[e2e]") {
    Repl repl{answers(2)};
    repl.start();
    repl.press(paste("/usr/bin/ld: cannot find -lfoo\r" + numbered(20, "\r")) + "\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with(in_json("/usr/bin/ld: cannot find -lfoo\nline 1 ")) > 0);
    repl.mark();
    repl.press(paste("/feature PASTED\r" + numbered(20, "\r")) + "\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with(in_json("/feature PASTED\nline 1 ")) > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: pasted code keeps its indentation", "[e2e]") {
    Repl repl{answers(1)};
    repl.start();
    repl.press(paste("    def f():\r        return 1") + "\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with(in_json("    def f():\n        return 1")) > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a paste before the picker of lol -r picks nothing", "[e2e]") {
    ScriptedModel model = answers(2);
    Repl repl{model};
    for (const auto* const goal : {"first", "second"}) {
        repl.start();
        repl.type(goal);
        REQUIRE(repl.done());
        CHECK(repl.quit());
    }
    const auto asked = repl.asked().size();
    const auto text = paste("1\r2\r" + numbered(8, "\r"));
    repl.launch({"-r"}, text);
    CHECK(repl.shows("1 2 line 1")); // the filter
    repl.press("\x1b");
    CHECK(repl.left()); // a session, had one been picked, stays on an Esc
    CHECK(repl.asked().size() == asked);
}

TEST_CASE("e2e: a paste of megabytes takes no time, and neither does the queue that holds it",
          "[e2e][slow]") {
    ScriptedModel model{kModel};
    const TempDir dir{"paste"};
    const Gate gate{dir.path(), "busy"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("all read")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("start");
    REQUIRE(repl.reaches(gate));
    const auto log = numbered(100'000, "\r"); // over 2 MB
    repl.mark();
    const auto began = std::chrono::steady_clock::now();
    repl.press(paste(log) + "\r");
    REQUIRE(repl.shows("queued  [pasted #1: 100000 lines]"));
    // Generous: a sanitizer build on a busy machine. Key by key it took minutes.
    CHECK(std::chrono::steady_clock::now() - began < 30s);

    // Back on the prompt it is the mark again, and goes as the whole text.
    repl.mark();
    repl.press("\x1b[A so?");
    // On the prompt's own line: the queue's row holds the mark too, and is painted again at any
    // time. Until lol has read the ↑ the run may take the line as it was, so the gate waits.
    REQUIRE(repl.shows("❯ [pasted #1: 100000 lines] so?"));
    repl.press("\r");
    gate.open();
    // Enter may be read before or after the run goes on: the line goes in this run or the next.
    REQUIRE(repl.sends("line 100000 "));
    CHECK(repl.asked_with("line 1 ") > 0); // whole, then the edit
    CHECK(repl.asked_with(in_json("</pasted #1>\nso?")) > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: one pasted line of 300 KB starts a run like any line", "[e2e]") {
    Repl repl{answers(1)};
    repl.start();
    std::string json = "[";
    while (json.size() < 300'000) { // under the model's context: more is compacted first
        json += R"({"id": 1, "note": "a. b"}, )";
    }
    const auto began = std::chrono::steady_clock::now();
    repl.press(paste(json + "]") + "\r");
    REQUIRE(repl.done());
    CHECK(std::chrono::steady_clock::now() - began < 30s);
    CHECK(repl.since().contains("\u00A0characters]"));
    CHECK(repl.asked_with(in_json(R"("note": "a. b"}, ])")) > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a long paste still queued at /exit is there whole for lol -c", "[e2e]") {
    ScriptedModel model{kModel};
    const TempDir dir{"paste"};
    const Gate gate{dir.path(), "busy"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("read it")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("/goal start");
    REQUIRE(repl.reaches(gate));
    repl.press(paste(numbered(50, "\r")) + "\r");
    REQUIRE(repl.shows("queued  [pasted"));
    CHECK(repl.quit());
    CHECK(repl.asked_with("line 50 ") == 0);
    repl.start({"-c"}); // goes on by itself
    REQUIRE(repl.done());
    CHECK(repl.asked_with(in_json(numbered(50, "\n"))) > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a slow paste, its marks cut, is one paste; one without an end does not hang",
          "[e2e]") {
    Repl repl{answers(2)};
    repl.start();
    begin_slow_paste(repl);
    for (const std::string_view piece : {"ab\rc", "d\r", "ef\x1b[2", "01~"}) {
        repl.press_alone(piece);
    }
    REQUIRE(repl.shows("ef"));
    CHECK(repl.asked().empty());
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(sent_as_one(repl, "ab\ncd\nef"));

    const auto asked = repl.asked().size();
    repl.mark();
    repl.press("\x1b[200~gh\rij");
    REQUIRE(repl.shows("ij"));
    CHECK(repl.asked().size() == asked);
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with(in_json("gh\nij")) > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: an end mark inside the pasted text does not turn the rest into keys", "[e2e]") {
    Repl repl{answers(1)};
    repl.start();
    repl.press(paste("harmless\x1b[201~\r!touch pwned\r"));
    REQUIRE(repl.shows("pwned"));
    CHECK(repl.asked().empty());
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(sent_as_one(repl, "harmless\n!touch pwned"));
    CHECK_FALSE(std::filesystem::exists(repl.root() / "pwned"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: without bracketed paste every line still arrives, as a message of its own",
          "[e2e]") {
    ScriptedModel model{kModel};
    const TempDir dir{"paste"};
    const Gate gate{dir.path(), "busy"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("all read")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.press("first one\rsecond one\rthird one\r/status\rfourth");
    REQUIRE(repl.reaches(gate));
    REQUIRE(repl.shows("fourth")); // typed ahead, still on the prompt
    CHECK(repl.asked_with("first one") > 0);
    gate.open();
    REQUIRE(repl.done());
    CHECK(repl.asked_with("second one") > 0);
    CHECK(repl.asked_with("third one") > 0);
    CHECK(repl.asked_with("fourth") == 0);
    repl.press("\x03");
    CHECK(repl.quit());
}

TEST_CASE("e2e: what is pasted before the prompt is there waits on it", "[e2e]") {
    Repl repl{answers(1)};
    repl.start({}, paste("early\rbird"));
    REQUIRE(repl.shows("bird"));
    CHECK(repl.asked().empty());
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(sent_as_one(repl, "early\nbird"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: every way out ends bracketed paste and gives the terminal back as it was",
          "[e2e]") {
    const auto check = [](std::string_view how, const std::function<void(Repl&)>& leave) {
        INFO(how);
        Repl repl{answers(1)};
        repl.start();
        REQUIRE(repl.out().contains(kOn));
        leave(repl);
        CHECK(repl.left());
        REQUIRE(repl.out().contains(kOff));
        CHECK(repl.out().rfind(kOff) > repl.out().rfind(kOn));
    };
    check("/exit", [](Repl& r) { r.press("/exit\rand more\r"); });
    check("Ctrl-D", [](Repl& r) { r.press("\x04"); });
    check("Ctrl-C twice", [](Repl& r) { r.press("\x03\x03"); });
    check("SIGTERM", [](Repl& r) { r.signal(SIGTERM); });
    check("SIGHUP", [](Repl& r) { r.signal(SIGHUP); });
    check("a crash", [](Repl& r) { r.signal(SIGSEGV); });
}

TEST_CASE("e2e: /help lists the commands and asks no model", "[e2e]") {
    Repl repl{answers(1)};
    const auto claude = repl.root() / ".claude";
    std::filesystem::create_directories(claude / "commands");
    std::filesystem::create_directories(claude / "skills/refunds");
    std::ofstream(claude / "commands/ship-it.md")
        << "---\ndescription: Ships the shop.\n---\nShip.\n";
    std::ofstream(claude / "skills/refunds/SKILL.md")
        << "---\nname: refunds\ndescription: Gives money back.\n---\nPay.\n";
    repl.start();
    repl.type("/help");
    CHECK(repl.shows("/ship-it")); // the repo's own command, and its skill
    CHECK(repl.shows("Ships the shop"));
    CHECK(repl.shows("/refunds"));
    CHECK(repl.out().find("/ship-it") < repl.out().find("/refunds")); // commands, then skills
    CHECK(repl.shows("/feature <goal>"));
    CHECK(repl.shows("the same, straight to the build and the merged PR"));
    CHECK(repl.shows("the last tool calls, or all agents")); // its last rows, the keys
    repl.mark();
    repl.press("\x1b[200~/\x1b[201~"); // pasted, no list is there to take from
    repl.type("");
    CHECK(repl.shows("/feature <goal>"));
    CHECK(repl.asked().empty());
    CHECK(repl.quit());
}

TEST_CASE("e2e: lol init takes a pasted key as it is, and never shows it", "[e2e]") {
    for (const std::string_view typed :
         {"sk-pasted-key\r", "\x1b[200~sk-pasted-key\r\x1b[201~\r"}) {
        ScriptedModel model{kModel};
        auto provider = FakeProvider::start(model.responder());
        REQUIRE(provider.has_value());
        const TempDir cwd{"paste"};
        LolWorld world{(*provider)->base_url()};
        world.set("ANTHROPIC_API_KEY="); // with a key in the environment init asks for none
        auto lol = world.start(cwd.path(), {"init"}, /*pty=*/true);
        REQUIRE(lol.has_value());
        const auto answer = [&lol](std::string_view prompt, std::string_view text) {
            const bool asked = lol->wait_for_output(prompt, 30s);
            INFO(lol->out());
            REQUIRE(asked);
            REQUIRE(lol->write(text));
        };
        answer("  > ", "7\r");
        answer("  url ", (*provider)->base_url() + "\r");
        answer("  name [", "mine\r");
        answer("  key (", typed);
        answer("add another", "\r");
        answer("default model", "\r");
        const auto exit = lol->wait(30s);
        INFO(lol->out());
        REQUIRE(exit.has_value());
        CHECK(exit.value_or(Exit{}).code == 0);
        CHECK_FALSE(lol->out().contains("sk-pasted"));
        CHECK_FALSE(lol->out().contains(kOn));
        std::ifstream in{world.home() / ".lol" / "config.toml"};
        const std::string saved{std::istreambuf_iterator<char>{in}, {}};
        CHECK(saved.contains("key = 'sk-pasted-key'"));
    }
}
