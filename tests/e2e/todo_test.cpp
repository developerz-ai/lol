// The todo list as the user sees it: printed when it is made and when a PR of it is finished,
// whole on /status, and in the done report with everything that was dropped or is still open;
// the next task starts a list of its own.
#include "support/anthropic_sse.hpp"
#include "support/repl.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace lol::e2e;

namespace {

constexpr const char* kModel = "claude-e2e-1";

} // namespace

TEST_CASE("e2e: the todo list by PR shows when it is made, whole on /status, and in the report",
          "[e2e]") {
    ScriptedModel model{kModel};
    const TempDir dir{"todo"};
    const Gate gate{dir.path(), "busy"}; // the first list is out before the second comes
    model.main({{Call{"t1",
                      "todo",
                      R"({"items":[{"text":"schema","status":"in_progress","pr":"db"},)"
                      R"({"text":"page","status":"pending","pr":"ui","needs":["db"]},)"
                      R"({"text":"csv","status":"dropped","pr":"ui","why":"not asked"}]})"}},
                {Call{"t0", "bash", gate.bash()}},
                {Call{"t2",
                      "todo",
                      R"({"items":[{"text":"schema","status":"done","pr":"db"},)"
                      R"({"text":"page","status":"done","pr":"ui","needs":["db"]},)"
                      R"({"text":"csv","status":"dropped","pr":"ui","why":"not asked"}]})"}},
                {Say{report("built")}},
                {Call{"t3", "todo", R"({"items":[{"text":"readme","status":"done"}]})"}},
                {Say{report("written")}}});
    model.judge({ScriptedModel::met(), ScriptedModel::met()});
    Repl repl{model};
    repl.start();
    repl.type("build it");
    REQUIRE(repl.reaches(gate));
    REQUIRE(repl.shows("plan · 2 PRs · 0 of 2 done")); // made
    CHECK(repl.since().contains("○ ui · 0/1 · needs db"));
    gate.open();
    REQUIRE(repl.done());
    CHECK(repl.since().contains("plan · 2 PRs · 2 done, 1 dropped")); // a PR of it was finished
    CHECK(repl.since().contains("plan      2 done, 1 dropped · ✗ csv: not asked"));

    repl.mark();
    repl.type("/status");
    // Its last line: an update read only in part counts as after a mark set in the middle of it.
    REQUIRE(repl.shows(" idle · "));
    CHECK(repl.since().contains("✗ csv: not asked")); // every item, the finished PRs' too
    CHECK(repl.since().contains("  ✓ schema"));

    repl.mark();
    repl.type("now the readme"); // a new task starts a new list: the last one's is settled
    REQUIRE(repl.done());
    CHECK_FALSE(repl.since().contains("plan      ")); // done whole: `done` says it
    CHECK_FALSE(repl.since().contains("csv"));
    REQUIRE(repl.quit());

    repl.start({"-c"}); // the list comes back with the session, on /status before any run
    repl.mark();
    repl.type("/status");
    REQUIRE(repl.shows("✓ readme"));
    CHECK(repl.quit());
}
