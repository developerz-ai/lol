// `ask`: the picks at the start of a bigger run, through the real binary on a terminal.
#include "support/lol.hpp"
#include "support/repl.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <iterator>
#include <string>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

const std::string kTwo =
    R"({"questions":[{"q":"Pay for a plan?","options":["no, use the router","yes"],"why":"workers cost a third"},)"
    R"({"q":"Page style?","options":["match the docs","bold"]}]})";
const std::string kOther = R"({"questions":[{"q":"Again?","options":["no","yes"]}]})";

// A model that asks with `args` and then reports.
ScriptedModel asks(const std::string& args) {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "ask", args}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    return model;
}

} // namespace

TEST_CASE("e2e: the picks at the start: Enter takes them as they stand", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.start();
    repl.type("a bigger goal");
    REQUIRE(repl.shows("Before I start: 2 picks (defaults in 60 s)"));
    CHECK(repl.shows("why: workers cost a third"));
    CHECK(repl.shows("\x1b]2;? lol · "));
    CHECK(repl.out().contains('\a'));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.shows("decided   Pay for a plan? no, use the router · Page style? match the docs"));
    CHECK(repl.asked_with("1. Pay for a plan?: no, use the router (chosen by the user)") > 0);
    CHECK(repl.asked_with("2. Page style?: match the docs (chosen by the user)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: an arrow changes one, a typed line is an answer of one's own", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.start({"a bigger goal"});
    REQUIRE(repl.shows("2 picks"));
    repl.press("\x1b[C"); // →
    REQUIRE(repl.shows("accepting in"));
    repl.press("\x1b[B"); // ↓
    repl.type("like our blog");
    REQUIRE(repl.shows("▸ like our blog"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Pay for a plan?: yes (chosen by the user)") > 0);
    CHECK(repl.asked_with("2. Page style?: like our blog (chosen by the user)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: after a goal typed at the prompt, the next line is an answer", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.start();
    repl.type("a bigger goal");
    REQUIRE(repl.shows("2 picks"));
    repl.press("\x1b[B"); // ↓
    repl.type("like our blog");
    REQUIRE(repl.shows("▸ like our blog"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("2. Page style?: like our blog (chosen by the user)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: nobody answers, and the run goes on with the defaults", "[e2e]") {
    const auto model = asks(kTwo);
    Repl repl{model};
    repl.world().set("LOL_TEST_PICKS_S=1");
    repl.start({"a bigger goal"});
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Pay for a plan?: no, use the router (default, no answer)") > 0);
    CHECK(repl.shows("Page style? match the docs (default)"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: a line begun before they came is queued, not an answer", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "look"};
    model.main(
        {{Call{"t0", "bash", gate.bash()}}, {Call{"t1", "ask", kTwo}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "look"};
    repl.start({"a bigger goal"});
    REQUIRE(repl.reaches(here));
    repl.press("also in ");
    REQUIRE(repl.shows("also in"));
    here.open();
    REQUIRE(repl.shows("2 picks"));
    repl.press("German\r");
    REQUIRE(repl.shows("⧗ queued  also in German"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("1. Pay for a plan?: no, use the router (chosen by the user)") > 0);
    CHECK(repl.asked_with("also in German") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks: Esc pauses, and the run is not asked again", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "ask", kTwo}}, {Call{"t1", "ask", kTwo}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start({"a bigger goal"});
    REQUIRE(repl.shows("2 picks"));
    const auto asked = repl.asked().size();
    repl.mark();
    repl.esc();
    REQUIRE(repl.shows("⏸ paused · a bigger goal"));
    CHECK(repl.asked().size() == asked);
    repl.mark();
    repl.type("go on");
    REQUIRE(repl.done());
    CHECK_FALSE(repl.since().contains("Before I start"));
    CHECK(repl.asked_with("1. Pay for a plan?: no, use the router (default, no answer)") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the picks stay with the run in a later lol", "[e2e]") {
    ScriptedModel model{kModel};
    const Gate gate{"", "work"};
    model.main({{Call{"t0", "ask", kTwo}},
                {Call{"t1", "bash", gate.bash()}},
                {Call{"t2", "ask", kOther}},
                {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate here{repl.root(), "work"};
    repl.start({"a bigger goal"});
    REQUIRE(repl.shows("2 picks"));
    repl.press("\x1b[C\r");
    REQUIRE(repl.reaches(here));
    repl.esc();
    REQUIRE(repl.shows("⏸ paused"));
    CHECK(repl.quit());
    repl.start({"-c"});
    repl.type("go on");
    REQUIRE(repl.done());
    CHECK_FALSE(repl.since().contains("Before I start"));
    CHECK(repl.shows("decided   Pay for a plan? yes"));
    CHECK(repl.asked_with("Again?: ") == 0); // the earlier answers, not new defaults
    CHECK(repl.quit());
}

TEST_CASE("e2e: ask is refused once the work has begun, and a second time", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "write", R"({"path":"new.txt","content":"x"})"}},
                {Call{"t1", "ask", kTwo}},
                {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    {
        Repl repl{model};
        repl.start({"a bigger goal"});
        REQUIRE(repl.done());
        CHECK_FALSE(repl.out().contains("Before I start"));
        CHECK(repl.asked_with("not asked: the work has begun") > 0);
        CHECK(repl.quit());
    }
    ScriptedModel twice{kModel};
    twice.main({{Call{"t0", "ask", kTwo}}, {Call{"t1", "ask", kOther}}, {Say{report("BUILT")}}});
    twice.judge({ScriptedModel::met()});
    Repl repl{twice};
    repl.start({"a bigger goal"});
    REQUIRE(repl.shows("2 picks"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("not asked: a run asks once") > 0);
    CHECK_FALSE(repl.out().contains("Again?"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a key typed as an answer reaches no model, no file and no report", "[e2e]") {
    const auto model = asks(kOther);
    Repl repl{model};
    repl.start({"a bigger goal"});
    REQUIRE(repl.shows("1 pick"));
    repl.type("use e2e-not-a-real-key");
    REQUIRE(repl.done());
    CHECK(repl.shows("decided   Again? use «redacted»"));
    CHECK(repl.asked_with("Again?: use «redacted» (chosen by the user)") > 0);
    CHECK(repl.asked_with("e2e-not-a-real-key") == 0);
    CHECK(repl.quit());
    std::string stored;
    for (const auto* name : {"lol.db", "lol.db-wal"}) {
        std::ifstream in(repl.world().home() / ".lol" / name, std::ios::binary);
        stored.append(std::istreambuf_iterator<char>(in), {});
    }
    CHECK(stored.contains("Again?: use"));
    CHECK_FALSE(stored.contains("e2e-not-a-real-key"));
}

TEST_CASE("e2e: lol -p has no way to ask, and a question screen draws no escape codes", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    Repl world{model};
    const auto ran = world.world().run(world.root(), {"-p", "a bigger goal"});
    REQUIRE(ran.has_value());
    CHECK(ran->exit.code == 0);
    CHECK(world.asked_with(R"("name":"ask")") == 0);

    const auto evil =
        asks(R"({"questions":[{"q":"a\u001b]52;c;U0VDUkVU\u0007b","options":["x","y"]}]})");
    Repl repl{evil};
    repl.start({"a bigger goal"});
    REQUIRE(repl.shows("1 pick"));
    repl.press("\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with(R"("name":"ask")") > 0);
    CHECK_FALSE(repl.out().contains("\x1b]52"));
    CHECK(repl.quit());
}
