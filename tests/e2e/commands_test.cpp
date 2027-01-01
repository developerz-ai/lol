// The REPL's own commands, `!cmd`, `@path`, `@agent`, Tab and Esc, through a real terminal.
#include "../support/fake_key.hpp" // shared with the unit tests
#include "support/repl.hpp"
#include <unistd.h>

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

std::int64_t thinking_budget(const std::string& request) {
    return boost::json::parse(request).at("thinking").at("budget_tokens").as_int64();
}

// A main agent that answers `turns` prompts, each judged met.
ScriptedModel answers(std::vector<std::string> turns) {
    ScriptedModel model{kModel};
    std::vector<ScriptedModel::Turn> script;
    for (auto& t : turns) {
        script.push_back({Say{report(t)}});
    }
    model.main(std::move(script));
    model.judge({ScriptedModel::met()});
    return model;
}

// In the script a gate's path is relative (the repo does not exist yet, and bash runs in it); the
// test waits on the same gate by its full path.

} // namespace

TEST_CASE("e2e: housekeeping commands answer without a model", "[e2e]") {
    Repl repl{answers({})};
    repl.start();
    INFO(repl.out());
    repl.type("/status");
    CHECK(repl.shows("idle · "));
    repl.type("/usage");
    CHECK(repl.shows("session  0 tok"));
    repl.type("/mcp");
    CHECK(repl.shows("no MCP server configured"));
    repl.type("/mcp add x y");
    CHECK(repl.shows("/mcp only lists"));
    repl.type("/effort");
    CHECK(repl.shows("the default: ")); // the slider stands at `auto`
    repl.press_alone("\x1b[C");
    repl.press_alone("\x1b[C");
    CHECK(repl.shows("a little thinking, for main and the workers"));
    repl.press_alone("\r");
    CHECK(repl.shows("thinking: low until you leave lol"));
    repl.type("/effort");
    CHECK(repl.shows("Enter takes it"));
    repl.esc(); // leaves it as it was
    repl.type("/effort auto");
    CHECK(repl.shows("thinking: auto ("));
    repl.type("/effort most");
    CHECK(repl.shows("/effort most: on claude-e2e-1 it takes auto, off, low, medium, high"));
    repl.type("/effort high");
    // Its list does not say that it thinks, so nothing is sent, and the prompt claims nothing.
    CHECK(
        repl.shows("thinking: high until you leave lol · nobody says that claude-e2e-1 can think"));
    CHECK_FALSE(repl.out().contains("(high)"));
    repl.type("/autocompact 50%");
    CHECK(repl.shows("autocompact: 50% · at "));
    repl.mark();
    repl.type("/autocompact");
    CHECK(repl.shows("Longer memory"));
    repl.press_alone("\x1b[D");
    repl.press_alone("\r");
    CHECK(repl.shows("autocompact: auto · at "));
    repl.type("/autocompact 400%");
    CHECK(repl.shows("takes a percentage"));
    repl.type("/resume");
    CHECK(repl.shows("no other session here"));
    repl.type("/nosuch thing");
    CHECK(repl.shows("/nosuch: no such command"));
    CHECK(repl.quit());
    CHECK(repl.asked().empty());
}

TEST_CASE("e2e: a housekeeping command typed while a run works never reaches the model", "[e2e]") {
    ScriptedModel model{kModel};
    model.judge({ScriptedModel::met()});
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("done at last")}}});
    model.reasons();
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"/goal go"});
    REQUIRE(repl.reaches(here));
    repl.mark();
    repl.type("/usage");
    CHECK(repl.shows("(judge, compaction and pulses included)"));
    for (const auto* command : {"clear", "resume", "compact", "autocompact off", "model"}) {
        repl.mark();
        repl.type(std::format("/{}", command));
        CHECK(repl.shows("runs between turns"));
    }
    repl.mark();
    repl.type("/effort high"); // the run's next request thinks more: nothing to wait for
    CHECK(repl.shows("thinking: high until you leave lol"));
    here.open();
    CHECK(repl.shows("judge: met"));
    // Main's request before and after it. This model is told a budget, not a level.
    const auto asked = repl.asked();
    REQUIRE(asked.size() > 1);
    REQUIRE(asked[1].contains("tool_result"));
    CHECK(thinking_budget(asked[1]) > thinking_budget(asked[0]));
    CHECK(repl.quit());
    for (const auto* text :
         {"/usage", "/clear", "/resume", "/compact", "/autocompact", "/effort"}) {
        INFO(text);
        CHECK(repl.asked_with(text) == 0);
    }
}

TEST_CASE("e2e: /clear starts a new session, /resume goes back to the old one", "[e2e]") {
    ScriptedModel model = answers({"first answer", "second answer"});
    model.reasons();
    Repl repl{model};
    repl.start();
    repl.type("OLD-GOAL say hello");
    REQUIRE(repl.done());
    repl.type("/effort high");
    REQUIRE(repl.shows("thinking: high"));
    repl.mark();
    repl.type("/clear");
    REQUIRE(repl.shows("· session "));
    CHECK(repl.shows("(high)")); // beside the model: set for this lol, not for the session
    repl.mark();
    repl.type("NEW-GOAL say hello");
    REQUIRE(repl.done());
    // main's request for the new goal carries nothing of the old conversation.
    std::size_t fresh = 0;
    for (const auto& body : repl.asked()) {
        if (body.contains("NEW-GOAL") && !body.contains("OLD-GOAL")) {
            ++fresh;
        }
        CHECK_FALSE((body.contains("NEW-GOAL") && body.contains("OLD-GOAL")));
    }
    CHECK(fresh > 0);

    repl.mark();
    repl.type("/resume 9");
    CHECK(repl.shows("pick 1 to 1"));
    repl.type("/resume 1");
    REQUIRE(repl.shows("· session "));
    repl.mark();
    repl.type("THIRD-GOAL and now?");
    REQUIRE(repl.shows("second answer"));
    bool back = false;
    for (const auto& body : repl.asked()) {
        back = back || (body.contains("THIRD-GOAL") && body.contains("OLD-GOAL"));
        CHECK_FALSE((body.contains("THIRD-GOAL") && body.contains("NEW-GOAL")));
    }
    CHECK(back);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a session taken up again shows how its last run ended", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("**THE-END** of it")}}, {Say{"PLAIN-ANSWER"}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("/goal THE-GOAL");
    REQUIRE(repl.done());
    REQUIRE(repl.shows("done · "));
    REQUIRE(repl.quit());

    repl.start({"-c"});
    CHECK(repl.shows("THE-END of it")); // drawn as it was
    CHECK(repl.shows("done · "));
    CHECK_FALSE(repl.since().contains("**THE-END**"));
    repl.press("\x0f"); // Ctrl-O
    CHECK(repl.shows("no tool call since this session was taken up again"));
    // Of a message, what main said.
    repl.type("and now?");
    REQUIRE(repl.shows("PLAIN-ANSWER"));
    REQUIRE(repl.done());
    REQUIRE(repl.quit());
    repl.start({"-c"});
    CHECK(repl.shows("PLAIN-ANSWER"));
    CHECK_FALSE(repl.since().contains("THE-END"));
    // Not where a line is the next thing, nor in a new session.
    REQUIRE(repl.quit());
    repl.start();
    CHECK_FALSE(repl.since().contains("PLAIN-ANSWER"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: the line after lol \"/clear\" runs in the new session", "[e2e]") {
    Repl repl{answers({"an answer"})};
    repl.start({"/clear"});
    REQUIRE(repl.shows("· session "));
    repl.type("FIRST-GOAL say hello");
    CHECK(repl.shows("an answer", 20s));
    CHECK(repl.quit());
}

TEST_CASE("e2e: /resume shows the sessions and goes on in the picked one", "[e2e]") {
    Repl repl{answers({"an answer", "answer after resume"})};
    for (const auto* goal : {"OLDER-GOAL say hello", "NEWER-GOAL say hello"}) {
        const auto ran = repl.world().run(repl.root(), {"-p", goal});
        REQUIRE(ran.has_value());
        REQUIRE(ran->exit.code == 0);
    }
    repl.start();
    repl.mark();
    repl.type("/resume");
    REQUIRE(repl.shows("OLDER-GOAL"));
    CHECK(repl.shows("NEWER-GOAL"));
    repl.press("2");
    REQUIRE(repl.shows("· session "));
    repl.type("LATER-GOAL go on");
    REQUIRE(repl.shows("answer after resume"));
    bool older = false;
    for (const auto& body : repl.asked()) {
        older = older || (body.contains("LATER-GOAL") && body.contains("OLDER-GOAL"));
    }
    CHECK(older);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the REPL shows a command that deletes", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"w", "write", R"({"path":"slept.txt","content":"by lol\n"})"}},
                {Call{"b", "bash", R"({"command":"git status --short && rm -rf slept.txt"})"}},
                {Say{report("cleaned up")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("clean up");
    REQUIRE(repl.done());
    INFO(repl.out());
    CHECK(repl.out().contains("bash rm -rf slept.txt"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: /clear does not give --max-cost back", "[e2e]") {
    ScriptedModel model = answers({"first answer", "second answer"});
    // 120 in + 42 out + 100 cached per reply. No cache price is listed, so the cost is unknown and
    // the cap counts the most it can be: $0.262.
    model.priced(1000).cached(100);
    Repl repl{model};
    repl.start({"--max-cost", "0.7"});
    repl.type("/goal say hello"); // the reply and the judge: $0.524
    REQUIRE(repl.done());
    repl.type("/clear");
    REQUIRE(repl.shows("· session "));
    const auto before = repl.asked().size();
    repl.mark();
    repl.type("say hello again"); // the first reply crosses what is left
    REQUIRE(repl.shows("stopped: budget"));
    REQUIRE(repl.stopped());
    CHECK(repl.asked().size() == before + 1);
    repl.mark();
    repl.type("/clear");
    CHECK(repl.shows("--max-cost is spent"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: !cmd shows its output and the model sees it with the next line", "[e2e]") {
    Repl repl{answers({"saw it"})};
    repl.start();
    repl.type("!echo from-the-shell-$((40 + 2)); exit 3");
    REQUIRE(repl.shows("from-the-shell-42"));
    CHECK(repl.shows("(exit 3, "));
    CHECK(repl.asked().empty()); // no run, nothing spent
    repl.type("what did I run?");
    REQUIRE(repl.shows("saw it"));
    CHECK(repl.asked_with("from-the-shell-42") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a !cmd that leaves a helper behind is over, and Up still finds the line", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("saw it")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"go"});
    REQUIRE(repl.reaches(here));
    repl.type("TYPED-LINE");
    REQUIRE(repl.shows("⧗ queued  TYPED-LINE"));
    repl.type("!sleep 600 & echo from-the-shell-$((40 + 2))");
    REQUIRE(repl.shows("(exit 0, ", 20s));
    repl.mark();
    repl.press("\x1b[A"); // Up takes the line back from behind the output's note
    CHECK(repl.shows("❯ TYPED-LINE", 20s));
    repl.press(" AGAIN\r");
    REQUIRE(repl.shows("⧗ queued  TYPED-LINE AGAIN"));
    here.open();
    REQUIRE(repl.done());
    CHECK(repl.asked_with("TYPED-LINE AGAIN") > 0);
    CHECK(repl.asked_with("from-the-shell-42") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: !cmd never shows or sends the provider key", "[e2e]") {
    Repl repl{answers({"ok"})};
    repl.start();
    repl.type("!echo key=$ANTHROPIC_API_KEY");
    REQUIRE(repl.shows("(exit 0, "));
    repl.type("and?");
    REQUIRE(repl.done());
    CHECK_FALSE(repl.out().contains("e2e-not-a-real-key"));
    CHECK(repl.asked_with("e2e-not-a-real-key") == 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: !cmd never shows or sends a key with a tab in it", "[e2e]") {
    // Failure first: the tab was four spaces before a key was looked for.
    Repl repl{answers({"ok"})};
    repl.world().set("BRAVE_API_KEY=one-1111-of-it\ttwo-2222-of-it");
    repl.start();
    repl.type(R"(!printf 'key=one-%d-of-it\ttwo-%d-of-it\n' 1111 2222)");
    REQUIRE(repl.shows("(exit 0, "));
    repl.type("and?");
    REQUIRE(repl.done());
    CHECK_FALSE(lol::test::holds_part_of_wide(repl.out()));
    CHECK(repl.asked_with("-1111-") == 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: Esc stops a !cmd, and quitting ends one", "[e2e]") {
    Repl repl{answers({})};
    const Gate first{repl.root(), "first"};
    const Gate second{repl.root(), "second"};
    repl.start();
    repl.type("!" + first.command());
    REQUIRE(repl.reaches(first));
    repl.esc();
    CHECK(repl.shows("stopped: Esc"));
    repl.type("!" + second.command());
    REQUIRE(repl.reaches(second));
    CHECK(repl.quit());
    CHECK(repl.asked().empty());
}

TEST_CASE("e2e: @path attaches the file, in a prompt and in a queued line", "[e2e]") {
    const Gate gate{"", "step"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("read both")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    std::ofstream(repl.root() / "one.txt") << "CONTENT-ONE";
    std::ofstream(repl.root() / "two.txt") << "CONTENT-TWO";
    const Gate here{repl.root(), "step"};
    repl.start();
    repl.type("compare @one.txt with the next");
    REQUIRE(repl.reaches(here));
    CHECK(repl.asked_with("CONTENT-ONE") > 0);
    repl.mark();
    repl.type("and @two.txt too");
    REQUIRE(repl.shows("⧗ queued  and @two.txt too"));
    here.open();
    REQUIRE(repl.shows("read both"));
    CHECK(repl.asked_with("CONTENT-TWO") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: @agent text reaches that agent and not main", "[e2e]") {
    const Gate gate{"", "agent"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "task", R"({"role":"worker","prompt":"AGENT-A work"})"}},
                {Say{report("all done")}}});
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"agent is done"}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "agent"};
    repl.start({"/goal go"});
    REQUIRE(repl.reaches(here));
    // Tab learns the agents right after their first paint: by the second one it has them.
    REQUIRE(repl.shows("● worker:1"));
    repl.mark();
    REQUIRE(repl.shows("● worker:1"));
    repl.mark();
    repl.press("@wor\t"); // Tab knows the live agents
    REQUIRE(repl.shows("@worker:1 "));
    repl.type("MAIL-TEXT use the pool");
    REQUIRE(repl.shows("→ worker:1: MAIL-TEXT"));
    here.open();
    REQUIRE(repl.shows("judge: met"));
    std::size_t to_agent = 0;
    for (const auto& body : repl.asked()) {
        if (body.contains("MAIL-TEXT")) {
            CHECK(body.contains("AGENT-A"));
            CHECK(body.contains("agent on a team run by a coordinator"));
            ++to_agent;
        }
    }
    CHECK(to_agent == 1);
    CHECK(repl.quit());
}

TEST_CASE("e2e: Tab completes commands and paths", "[e2e]") {
    Repl repl{answers({"read it"})};
    std::ofstream(repl.root() / "unique-name.txt") << "TAB-CONTENT";
    std::filesystem::create_directories(repl.root() / ".claude" / "commands");
    std::ofstream(repl.root() / ".claude" / "commands" / "held.md") << "Say hello.\n";
    repl.start();
    REQUIRE(repl.shows("0 tok")); // the status line's first paint: Tab has its names by then
    repl.press("/usa\t");
    REQUIRE(repl.shows("/usage"));
    repl.press("\r");
    CHECK(repl.shows("session  0 tok"));
    repl.mark();
    repl.press("/he\t"); // the repo's own
    CHECK(repl.shows("/held"));
    repl.press("\x15"); // Ctrl-U: an empty prompt again
    repl.press("read @uniq\t");
    REQUIRE(repl.shows("unique-name.txt"));
    repl.press("\r");
    REQUIRE(repl.shows("read it"));
    CHECK(repl.asked_with("TAB-CONTENT") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: Esc pauses the run; nothing is asked until a line continues it", "[e2e]") {
    const Gate gate{"", "step"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("replanned")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"/goal FIRST-GOAL fix the build"});
    REQUIRE(repl.reaches(here));
    repl.mark();
    repl.esc();
    REQUIRE(repl.shows("⏸ paused · FIRST-GOAL"));
    CHECK(repl.shows("\x1b]2;⏸ lol")); // the window says so too
    const auto asked = repl.asked().size();
    repl.esc(); // a second one does nothing
    repl.mark();
    repl.type("/status");
    CHECK(repl.shows("paused · "));
    repl.type("/usage");
    CHECK(repl.shows("session  "));
    CHECK(repl.asked().size() == asked);

    repl.mark();
    repl.type("SECOND-LINE use make instead");
    REQUIRE(repl.shows("judge: met"));
    CHECK(repl.out().contains("replanned"));
    // The judge still judges the first goal, not the line that continued it.
    bool judged = false;
    for (const auto& body : repl.asked()) {
        judged = judged || (body.contains("You are the judge") && body.contains("FIRST-GOAL"));
    }
    CHECK(judged);
    CHECK(repl.asked_with("SECOND-LINE") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a line queued before Esc continues the run at once", "[e2e]") {
    const Gate gate{"", "step"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("took the queued line")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"/goal FIRST-GOAL fix the build"});
    REQUIRE(repl.reaches(here));
    repl.type("QUEUED-LINE use make");
    REQUIRE(repl.shows("⧗ queued  QUEUED-LINE"));
    repl.esc();
    REQUIRE(repl.shows("took the queued line"));
    REQUIRE(repl.shows("judge: met"));
    CHECK(repl.asked_with("QUEUED-LINE") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: /goal replaces a paused run", "[e2e]") {
    const Gate gate{"", "step"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("the other thing")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"/goal FIRST-GOAL fix the build"});
    REQUIRE(repl.reaches(here));
    repl.esc();
    REQUIRE(repl.shows("⏸ paused"));
    repl.type("/goal OTHER-GOAL write docs");
    REQUIRE(repl.shows("judge: met"));
    for (const auto& body : repl.asked()) {
        if (body.contains("You are the judge")) {
            CHECK(body.contains("OTHER-GOAL"));
        }
    }
    CHECK(repl.quit());
}

TEST_CASE("e2e: a run that never got to work says why, once", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("fine")}}});
    std::string line = "fix it";
    std::string why = "no such plan for this key";
    SECTION("the provider refused its first request") {
        model.refuses_once(0, why);
    }
    SECTION("its file cannot be read") {
        if (::geteuid() == 0) {
            SKIP("root reads through mode 000");
        }
        line = "fix it as in @notes.txt";
        why = "ermission denied";
    }
    Repl repl{model};
    std::ofstream(repl.root() / "notes.txt") << "mind the fee\n";
    std::filesystem::permissions(repl.root() / "notes.txt", std::filesystem::perms::none);
    repl.start();
    repl.mark();
    const auto from = repl.out().size();
    repl.type(line);
    REQUIRE(repl.shows(why));
    REQUIRE(repl.quit());
    auto shown = repl.out().substr(from);
    constexpr std::string_view kTitle = "\x1b]2;"; // it names the reason, too
    for (auto at = shown.find(kTitle); at != std::string::npos; at = shown.find(kTitle)) {
        shown.erase(at, shown.find('\a', at) - at + 1);
    }
    INFO(shown);
    const auto at = shown.find(why);
    REQUIRE(at != std::string::npos);
    CHECK(shown.find(why, at + 1) == std::string::npos);
}

TEST_CASE("e2e: quitting while paused keeps the run; lol -c waits for a line", "[e2e]") {
    const Gate gate{"", "step"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("went on")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"/goal FIRST-GOAL fix the build"});
    REQUIRE(repl.reaches(here));
    repl.esc();
    REQUIRE(repl.shows("⏸ paused"));
    REQUIRE(repl.quit());
    const auto asked = repl.asked().size();
    repl.start({"-c"});
    REQUIRE(repl.shows("⏸ paused · FIRST-GOAL"));
    repl.type("/status");
    CHECK(repl.shows("paused · "));
    CHECK(repl.asked().size() == asked); // it waits
    repl.type("go on");
    REQUIRE(repl.shows("judge: met"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a line that continues a paused run brings its @path along, in -p too", "[e2e]") {
    const Gate gate{"", "step"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("read it")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    std::ofstream(repl.root() / "more.txt") << "CONTENT-MORE";
    const Gate here{repl.root(), "step"};
    repl.start({"/goal FIRST-GOAL fix the build"});
    REQUIRE(repl.reaches(here));
    repl.esc();
    REQUIRE(repl.shows("⏸ paused"));
    REQUIRE(repl.quit());
    const auto ran = repl.world().run(repl.root(), {"-c", "-p", "use @more.txt"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    std::size_t carried = 0;
    for (const auto& body : repl.asked()) {
        if (body.contains("CONTENT-MORE")) {
            ++carried;
            // Once: attached twice, the file would be paid for twice on every step.
            CHECK(body.find("CONTENT-MORE") == body.rfind("CONTENT-MORE"));
        }
    }
    CHECK(carried == 1);
}
