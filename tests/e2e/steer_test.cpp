// What a person sees and can do while a run works: their line reaches main during a long command,
// main has a row of its own, and a helper has the name its file in .claude/agents gives it.
#include "support/repl.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <string>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

} // namespace

TEST_CASE("e2e: a line typed while main waits for a long command reaches it at once", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "long"};
    model.main({{Call{"t0", "bash", gate.bash("echo THE-GATE-$((40+2))")}},
                {Say{"on it"}},
                {Say{report("both done")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "long"};
    repl.start({"go"});
    REQUIRE(repl.reaches(here));
    repl.type("LOOK-AT-THIS-NOW");
    // The command still runs: nobody has opened its gate.
    REQUIRE(repl.sends("LOOK-AT-THIS-NOW"));
    CHECK(repl.asked_with("THE-GATE-42") == 0);
    here.open();
    CHECK(repl.sends("THE-GATE-42")); // it was not killed, and its end is heard
    REQUIRE(repl.done());
    CHECK(repl.quit());
}

TEST_CASE("e2e: main's row says what it does while a command runs", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("done")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"go"});
    REQUIRE(repl.reaches(here));
    CHECK(repl.shows("● main"));
    CHECK(repl.shows("bash "));
    here.open();
    REQUIRE(repl.done());
    CHECK(repl.quit());
}

TEST_CASE("e2e: an agent of .claude/agents is offered to main and shows its own name", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "agent"};
    model.main({{Call{"t0",
                      "task",
                      R"({"role":"ui-terminal","prompt":"AGENT-A do it","files_owned":["src/**"],)"
                      R"("background":true})"}},
                {Say{report("done")}},
                {Say{report("done")}}});
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"A-REPORT"}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    std::filesystem::create_directories(repl.root() / ".claude/agents");
    std::ofstream{repl.root() / ".claude/agents/ui-terminal.md"}
        << "---\nname: ui-terminal\ndescription: Owns the REPL and the status line.\n---\n"
           "You own the terminal.\n";
    const Gate here{repl.root(), "agent"};
    repl.start({"go"});
    REQUIRE(repl.reaches(here));
    CHECK(repl.shows("● ui-terminal"));
    CHECK_FALSE(repl.out().contains("ui-terminal:src"));
    CHECK(repl.asked_with("Owns the REPL and the status line") > 0);
    here.open();
    CHECK(repl.shows("ui-terminal · A-REPORT"));
    REQUIRE(repl.done());
    CHECK(repl.quit());
}
