// What a run shows while it works and when it ends: the status line, the flight map, the agent
// rows, the pulse, the title, the done report; in the REPL and for -p.
#include "../support/platform.hpp"
#include "support/repl.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

constexpr const char* kTodo =
    R"({"items":[{"text":"one","status":"done"},{"text":"two","status":"in_progress"},)"
    R"({"text":"three","status":"pending"},{"text":"four","status":"pending"}]})";

// Main writes a file, keeps a todo list, then a worker holds at `gate`.
ScriptedModel building(const Gate& gate) {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "write", R"({"path":"new.txt","content":"a\nb\n"})"}},
                {Call{"t1", "todo", kTodo}},
                {Call{"t2", "bash", R"({"command":"echo ROUTINE-OUTPUT"})"}},
                {Call{"t3", "task", R"({"role":"worker","prompt":"AGENT-A work"})"}},
                {Call{"t4", "bash", R"({"command":"./test.sh; make test || true"})"}},
                {Say{report("all built")}}});
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"agent is done"}}});
    model.judge({ScriptedModel::met()});
    return model;
}

} // namespace

TEST_CASE("e2e: the live view of a run", "[e2e]") {
    ScriptedModel model = building(Gate{"", "agent"});
    model.priced(1000);
    model.pulse("done new.txt written\nnow worker:1 at the gate\nnext three, four\n"
                "ETA ~45 min (±15)");
    Repl repl{model};
    const Gate gate{repl.root(), "agent"};
    repl.start({"LIVE-GOAL build it"});
    REQUIRE(repl.reaches(gate));

    // The flight map and the status line: the stage with the todo's progress, the totals.
    CHECK(repl.shows("build ━━░░░░░░░ ── ship ○"));
    CHECK(repl.shows("LIVE-GOAL"));
    CHECK(repl.shows("1/4 done"));
    CHECK(repl.shows("subs "));
    CHECK(repl.shows("ETA ?")); // one item, finished in seconds, says nothing of the other three
    // The worker's call is its row, not a line of the scrollback.
    CHECK(repl.shows("● worker:1"));
    CHECK_FALSE(repl.out().contains("✓ worker:1"));
    CHECK_FALSE(repl.out().contains("✗ worker:1"));
    // Only what changed something is printed.
    CHECK(repl.shows("✓ write new.txt +2"));
    CHECK_FALSE(repl.out().contains("✓ bash")); // its row alone said what it ran
    // The window title: stage, progress, money.
    CHECK(repl.shows("\x1b]2;lol · "));
    CHECK(repl.shows("build 25%"));

    repl.mark();
    repl.press("\x0f"); // Ctrl-O: the last tools, the last one with its output
    CHECK(repl.shows("✓ bash echo ROUTINE-OUTPUT"));
    CHECK(repl.shows("    ROUTINE-OUTPUT"));
    repl.mark();
    repl.press("\x14"); // Ctrl-T: every agent with its tokens and cost
    CHECK(repl.shows("cached"));
    CHECK(repl.shows("● main"));

    repl.mark();
    repl.press("\x13"); // Ctrl-S: a pulse
    REQUIRE(repl.shows("now     worker:1 at the gate"));
    CHECK(repl.shows("ETA     ?")); // without a pace the model's 45 minutes are a guess
    CHECK_FALSE(repl.out().contains("(±15)"));
    CHECK(repl.asked_with("Write a progress pulse") == 1);
    CHECK(repl.asked_with("in_progress: two") == 1); // from the run's state

    gate.open();
    REQUIRE(repl.shows("judge: met"));
    REQUIRE(repl.shows("done · "));
    CHECK(repl.shows("changed   new.txt (+2 −0, 1 file)"));
    CHECK(repl.shows("\x1b]2;✓ lol"));
    CHECK(repl.out().contains('\a'));
    CHECK(repl.quit());
}

TEST_CASE("e2e: /status in a run is one pulse, and it counts toward --max-cost", "[e2e]") {
    const Gate gate{"", "step"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("never asked for")}}});
    model.judge({ScriptedModel::met()});
    model.priced(1000); // $0.162 a reply
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"--max-cost", "0.3", "go"});
    REQUIRE(repl.reaches(here));
    repl.type("/status"); // the second reply: $0.324 crosses the cap
    REQUIRE(repl.shows("stopped: budget"));
    CHECK(repl.asked().size() == 2);
    CHECK(repl.quit());
    CHECK(repl.asked().size() == 2);
}

TEST_CASE("e2e: a question shows no flight map and claims nothing", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("because")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start({"why?"});
    REQUIRE(repl.shows("done · "));
    CHECK_FALSE(repl.out().contains("ship ○"));
    CHECK_FALSE(repl.out().contains("changed   "));
    CHECK_FALSE(repl.out().contains("verified  "));
    CHECK_FALSE(repl.out().contains('$')); // the price is unknown: no money, not $0
    CHECK(repl.quit());
}

TEST_CASE("e2e: the queue shows under the prompt and ↑ takes the last line back", "[e2e]") {
    const Gate gate{"", "step"};
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("finished")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"go"});
    REQUIRE(repl.reaches(here));
    repl.type("LINE-ONE");
    REQUIRE(repl.shows("⧗ queued  LINE-ONE"));
    repl.type("LINE-TWO");
    REQUIRE(repl.shows("⧗ queued  LINE-TWO"));
    repl.mark();
    repl.press("\x1b[A");              // ↑: back on the prompt
    REQUIRE(repl.shows("❯ LINE-TWO")); // the queue's row says LINE-TWO as well
    repl.esc();                        // drop it
    here.open();
    REQUIRE(repl.shows("judge: met"));
    CHECK(repl.asked_with("LINE-ONE") > 0);
    CHECK(repl.asked_with("LINE-TWO") == 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: /init is suggested once in a repo without instructions", "[e2e]") {
    ScriptedModel model{kModel};
    Repl repl{model};
    repl.start();
    CHECK_FALSE(repl.out().contains("/init writes one")); // calc has a CLAUDE.md
    CHECK(repl.quit());
    std::filesystem::remove(repl.root() / "CLAUDE.md");
    repl.start();
    CHECK(repl.shows("/init writes one"));
    CHECK(repl.quit());
    repl.start();
    CHECK_FALSE(repl.out().contains("/init writes one"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: -p writes its pulses to stderr, and stdout stays the report", "[e2e]") {
    // The run holds until the pulse was asked for, however slow the machine is.
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("REPORT-TEXT")}}});
    model.judge({ScriptedModel::met()});
    model.pulse("done nothing finished yet\nnow PULSE-NOW\nnext c\nETA ~10 min (±5)");
    Repl world{model};
    world.world().set("LOL_TEST_PULSE_S=1");
    const Gate here{world.root(), "step"};
    auto child = world.world().start(world.root(), {"-p", "go"}, /*pty=*/false);
    REQUIRE(child.has_value());
    const bool pulsed = child->read_until(60s, [&] { return child->err().contains("PULSE-NOW"); });
    here.open();
    const auto exit = child->wait(60s);
    INFO(child->err());
    CHECK(pulsed);
    CHECK(exit.transform([](const auto& e) { return e.code; }) == 0);
    CHECK_FALSE(child->err().contains("nothing finished yet")); // no item ticked off: not known
    CHECK_FALSE(child->out().contains("PULSE-NOW"));
    CHECK(child->out().contains("REPORT-TEXT"));
}

TEST_CASE("e2e: -p goes on when its stderr takes nothing", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("REPORT-TEXT")}}});
    model.judge({ScriptedModel::met()});
    model.pulse("done a\nnow b\nnext c\nETA ~10 min (±5)");
    Repl world{model};
    world.world().set("LOL_TEST_PULSE_S=1");
    const Gate here{world.root(), "step"};
    auto child = Child::spawn({.argv = {"/bin/sh",
                                        "-c",
                                        std::format(R"(exec "$0" -p go 2{})", lol::test::kFullDisk),
                                        lol_binary().string()},
                               .cwd = world.root(),
                               .env = world.world().env(),
                               .stdin_data = {}});
    REQUIRE(child.has_value());
    CHECK(child->read_until(60s, [&] { return world.asked_with("Write a progress pulse") > 0; }));
    (void)child->wait_for_output("\x01never\x01", 1s); // the pulse is written meanwhile
    here.open();
    CHECK(child->wait(60s).transform([](const auto& e) { return e.code; }) == 0);
    CHECK(child->out().contains("REPORT-TEXT"));
}

TEST_CASE("e2e: --json carries pulse and status events", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "todo", kTodo}},
                {Call{"t1", "bash", gate.bash()}},
                {Say{report("REPORT-TEXT")}}});
    model.judge({ScriptedModel::met()});
    model.pulse("done a · b\nnow c\nnext d\nETA ~10 min (±5)");
    Repl world{model};
    world.world().set("LOL_TEST_PULSE_S=1");
    const Gate here{world.root(), "step"};
    auto child = world.world().start(world.root(), {"-p", "--json", "go"}, /*pty=*/false);
    REQUIRE(child.has_value());
    CHECK(child->wait_for_output(R"("t":"pulse")", 60s));
    here.open();
    REQUIRE(child->wait(60s).has_value());
    boost::json::object pulse;
    boost::json::object status;
    std::string last;
    std::istringstream lines{child->out()};
    for (std::string line; std::getline(lines, line);) {
        const auto event = boost::json::parse(line).as_object(); // every line is an event
        last = event.at("t").as_string();
        if (last == "pulse") {
            pulse = event;
        } else if (last == "status") {
            status = event;
        }
    }
    CHECK(last == "done");
    REQUIRE(pulse.contains("done"));
    CHECK(pulse.at("done").as_array().size() == 2);
    CHECK(pulse.at("now").as_array().size() == 1);
    REQUIRE(status.contains("progress"));
    CHECK(status.at("progress").as_array()[0].as_int64() == 1);
    CHECK(status.at("progress").as_array()[1].as_int64() == 4);
    CHECK(status.at("tokens").as_int64() > 0);
    CHECK(status.at("cost_usd").is_null());
    CHECK_FALSE(child->err().contains("now     c")); // the stream has it
}
