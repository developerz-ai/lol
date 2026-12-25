// The goal the judge holds a run to is all the user said, however often the run stopped. Seen on
// v1.1.0: "keep the http server sync", typed mid-run, was gone after an Esc, and the judge ordered
// the server to be made async.
#include "support/repl.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <filesystem>
#include <string>
#include <string_view>

using namespace lol::e2e;

namespace {

// The goal in the last question to the judge.
std::string judged_goal(const Repl& repl) {
    std::string goal;
    for (const auto& body : repl.asked()) {
        if (body.contains("You are the judge")) {
            const auto from = body.find("Goal:");
            goal = body.substr(from, body.find("Done-when list:", from) - from);
        }
    }
    return goal;
}

} // namespace

TEST_CASE("e2e: a line typed mid-run still counts for the judge after an Esc or a kill", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    const Gate one{"", "one"};
    const Gate two{"", "two"};
    model.main({{Call{"t0", "bash", one.bash()}},
                {Call{"t1", "bash", two.bash()}},
                {Say{report("DONE-AS-ASKED")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const Gate at_one{repl.root(), "one"};
    const Gate at_two{repl.root(), "two"};
    repl.start();
    repl.type("/goal MAKE-IT-ASYNC");
    REQUIRE(repl.reaches(at_one));
    repl.type("KEEP-THE-SERVER-SYNC");
    REQUIRE(repl.shows("⧗ queued  KEEP-THE-SERVER-SYNC")); // taken, not only echoed
    at_one.open();
    REQUIRE(repl.sends("KEEP-THE-SERVER-SYNC")); // the model has read it
    REQUIRE(repl.reaches(at_two));
    if (GENERATE(false, true)) {
        repl.kill();
        std::filesystem::remove(at_two.reached());
        repl.start({"-c", "NO-NEW-DEPS"});
        REQUIRE(repl.reaches(at_two)); // the step the kill cut short
        at_two.open();
    } else {
        repl.esc();
        REQUIRE(repl.shows("⏸ paused"));
        repl.type("NO-NEW-DEPS");
    }
    REQUIRE(repl.shows("judge: met"));
    const auto goal = judged_goal(repl);
    INFO(goal);
    CHECK(goal.contains("MAKE-IT-ASYNC"));
    CHECK(goal.contains("KEEP-THE-SERVER-SYNC"));
    CHECK(goal.contains("NO-NEW-DEPS"));
    CHECK(repl.quit());
}
