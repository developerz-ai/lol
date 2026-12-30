// What lol.db keeps of the work of a session, and what the next one tells the model of it.
#include "lol/agent/compact.hpp"
#include "lol/agent/report.hpp"
#include "lol/app/unfinished.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>

using namespace lol;
using namespace lol::app;

TEST_CASE("unfinished: the plain line at work is stored beside a run, never as one", "[app]") {
    WorkState state;
    state.message = "what is \"here\"?\n";
    const auto stored = to_json(state);
    const auto back = work_state_from(stored);
    CHECK(back.message == state.message);
    CHECK_FALSE(back.run.has_value());
    CHECK_FALSE(stored.contains("\"run\"")); // v1.7 and older take up whatever stands there
    CHECK_FALSE(to_json(WorkState{}).contains("message"));
}

TEST_CASE("unfinished: what was the user's at the last line is kept for the next", "[app]") {
    WorkState state;
    state.user_work =
        guards::UserWork{.root = "/repo",
                         .files = {{.path = "notes.txt", .hash = 7, .untracked = true}},
                         .as_of = 5};
    CHECK(work_state_from(to_json(state)).user_work == state.user_work);

    // A run has a record of its own.
    state.run.emplace();
    state.run->goal = "/serve";
    state.run->as_message = true;
    const auto back = work_state_from(to_json(state));
    CHECK_FALSE(back.user_work.has_value());
    REQUIRE(back.run.has_value());
    CHECK(back.run.value_or(Unfinished{}).as_message);
}

TEST_CASE("unfinished: that a part of the cost was lol's own estimate is kept", "[app]") {
    CHECK(work_state_from(to_json(WorkState{.run = std::nullopt, .estimated = true})).estimated);
    const auto exact = to_json(WorkState{});
    CHECK_FALSE(exact.contains("estimated")); // reads as it always did
    CHECK_FALSE(work_state_from(exact).estimated);
}

TEST_CASE("unfinished: a plain goal of v1.7 is still a run that goes on", "[app]") {
    const auto back = work_state_from(
        R"({"run":{"goal":"add auth","done_when":[],"gaps":[],"model":"","judged":true,)"
        R"("paused":false},"todo":[]})");
    REQUIRE(back.run.has_value());
    CHECK(back.run.value_or(Unfinished{}).goal == "add auth");
    CHECK(back.run.value_or(Unfinished{}).judged);
    CHECK(back.message.empty());
    CHECK_FALSE(back.run.value_or(Unfinished{}).as_message);
    CHECK_FALSE(back.user_work.has_value());
}

TEST_CASE("unfinished: only a line without a command joins the open run", "[app]") {
    const agent::imports::CommandCatalog none;
    CHECK(adds_to_open_run(agent::parse_input("use the pool", none)));
    CHECK(adds_to_open_run(agent::parse_input("/src/main.cpp crashes", none)));
    CHECK_FALSE(adds_to_open_run(agent::parse_input("/goal use the pool", none)));
    CHECK_FALSE(adds_to_open_run(agent::parse_input("/planx a pool", none)));
}

TEST_CASE("unfinished: a run taken up again gets its rules first, when they are lost", "[app]") {
    Unfinished run;
    run.goal = "THE-GOAL";
    const auto plain = after_resume(run, "and tests");
    CHECK(plain.starts_with("lol was closed before this run was done."));
    CHECK(after_resume(run, "and tests", "# /goal\n\nTHE-RULES") ==
          "# /goal\n\nTHE-RULES\n\n" + plain);
}

TEST_CASE("unfinished: a run that no judge could weigh is told what it owes", "[app]") {
    // Failure first: main was told that the run was not done, and nothing of the judge. In a new
    // lol that has no commands to go by, so "it is all done" is no proof for it.
    Unfinished run;
    run.goal = "THE-GOAL";
    constexpr std::string_view kAgain = "run the checks again, then give the whole report";
    CHECK_FALSE(after_resume(run, "").contains(kAgain));
    CHECK(after_stop(run, "go on").starts_with("The run stopped before it was done."));
    run.gaps = {"docs", std::string(agent::kNoJudge)};
    CHECK(after_resume(run, "").contains(std::format("- {}\n", agent::kNoJudge)));
    CHECK(after_resume(run, "").contains(kAgain));
    const auto here = after_stop(run, "go on");
    CHECK(here.starts_with(agent::kNoJudge));
    CHECK_FALSE(here.contains(kAgain)); // its commands are still known
    CHECK(here.ends_with("go on"));
}

TEST_CASE("unfinished: what the user adds belongs to the goal, which is still known without it",
          "[app]") {
    Unfinished run;
    run.goal = "THE-GOAL\nin two lines";
    CHECK(first_goal(run) == "THE-GOAL\nin two lines");
    add_to_goal(run, "and tests");
    add_to_goal(run, "go on");
    CHECK(run.goal == "THE-GOAL\nin two lines\nThe user added: and tests\nThe user added: go on");
    CHECK(first_goal(run) == "THE-GOAL\nin two lines");

    agent::Pins typed; // while it ran
    typed.goal = "THE-GOAL";
    typed.user_lines = {"no PR"};
    run.goal = typed.goal_with_user_lines();
    REQUIRE(run.goal.contains("no PR"));
    add_to_goal(run, "go on");
    CHECK(first_goal(run) == "THE-GOAL");
}

TEST_CASE("unfinished: a cut-off line says by what, and that it is not to be taken up", "[app]") {
    CHECK(cut_off_note(CutOff::esc).contains("stopped you here (Esc)"));
    CHECK(cut_off_note(CutOff::closed).contains("lol was closed here"));
    CHECK(cut_off_note(CutOff::failed).contains("cut off here"));
    for (const auto by : {CutOff::esc, CutOff::closed, CutOff::failed}) {
        const auto note = cut_off_note(by);
        CHECK(note.starts_with("<lol-reminder>"));
        CHECK(note.ends_with(
            "Go on with it only if the user's next message says so.</lol-reminder>"));
    }
}
