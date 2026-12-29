// The last report of a run is about all of it, however often lol stopped on the way
// (04-commands § /resume): files, tokens, cost and checks, and nothing of another run.
#include "lol/store/db.hpp"

#include "support/repl.hpp"

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;

namespace {

constexpr const char* kModel = "claude-e2e-1";

// One line into a file of its own.
Call writes(const char* id, std::string_view file) {
    return {id, "write", std::format(R"({{"path":"{}","content":"x\n"}})", file)};
}

// $1.62 a reply: 162 tokens each (support/anthropic_sse.cpp), the judge's too.
ScriptedModel priced_model(std::vector<ScriptedModel::Turn> turns) {
    ScriptedModel model{kModel};
    model.main(std::move(turns));
    model.judge({ScriptedModel::met()});
    model.priced(10'000);
    return model;
}

lol::store::Db open_db(Repl& repl) {
    auto db = lol::store::Db::open(repl.world().home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    return std::move(*db);
}

Captured ran(Repl& repl, std::vector<std::string> args) {
    auto out = repl.world().run(repl.root(), std::move(args));
    REQUIRE(out.has_value());
    return std::move(*out);
}

} // namespace

TEST_CASE("e2e: a run stopped twice reports all of it, and the next one only itself", "[e2e]") {
    const auto model = priced_model({{writes("w1", "one.txt")},
                                     {writes("w2", "two.txt")},
                                     {Say{report("BUILT")}},
                                     {Say{report("ANOTHER")}}});
    Repl repl{model};
    const auto first = ran(repl, {"-p", "--max-turns", "1", "make two files"});
    INFO(show(first));
    REQUIRE(first.exit.code == 3);
    CHECK(first.out.contains(" · $1.62 · 162 tok"));
    CHECK(first.out.contains("one.txt (+1 −0, 1 file)"));

    const auto second = ran(repl, {"-p", "-c", "--max-turns", "1", "go on"});
    INFO(show(second));
    REQUIRE(second.exit.code == 3);
    CHECK(second.out.contains(" · $3.24 · 324 tok"));
    CHECK(second.out.contains("one.txt, two.txt (+2 −0, 2 files)"));
    CHECK_FALSE(second.err.contains("unknown"));

    const auto done = ran(repl, {"-p", "-c", "go on"});
    INFO(show(done));
    REQUIRE(done.exit.code == 0);
    CHECK(done.err.ends_with(" · $6.48 · 648 tok\n")); // three replies and the judge

    // It is over: a line in the same session is a run of its own.
    const auto next = ran(repl, {"-p", "-c", "say hello"});
    INFO(show(next));
    REQUIRE(next.exit.code == 0);
    CHECK(next.err.ends_with(" · $3.24 · 324 tok\n"));
}

TEST_CASE("e2e: /goal in the session of an open run counts from zero", "[e2e]") {
    const auto model = priced_model({{writes("w1", "one.txt")}, {writes("w2", "two.txt")}});
    Repl repl{model};
    REQUIRE(ran(repl, {"-p", "--max-turns", "1", "make a file"}).exit.code == 3);
    const auto other = ran(repl, {"-p", "-c", "--max-turns", "1", "/goal make another"});
    INFO(show(other));
    REQUIRE(other.exit.code == 3);
    CHECK(other.out.contains(" · $1.62 · 162 tok"));
    CHECK(other.out.contains("two.txt (+1 −0, 1 file)"));
    CHECK_FALSE(other.out.contains("one.txt"));
}

TEST_CASE("e2e: a run that outlives a kill -9 reports what was billed and changed before it",
          "[e2e]") {
    const Gate gate{"", "held"};
    const auto model = priced_model({{writes("w1", "one.txt")},
                                     {Call{"b1", "bash", gate.bash()}},
                                     {writes("w2", "two.txt")},
                                     {Say{report("BUILT")}}});
    Repl repl{model};
    const Gate here{repl.root(), "held"};
    repl.start({"/goal make two files"});
    REQUIRE(repl.reaches(here));
    repl.kill();
    std::filesystem::remove(here.reached());

    repl.start({"-c"}); // it goes on by itself
    REQUIRE(repl.reaches(here));
    here.open();
    REQUIRE(repl.done());
    INFO(repl.since());
    // Two replies before the kill, four after it (one of them the judge's). `~`: one in flight
    // when it was killed would be missing.
    CHECK(repl.shows("~$9.72 · 972 tok"));
    CHECK(repl.shows("one.txt, two.txt (+2 −0, 2 files)"));
    CHECK(repl.shows("before lol was killed"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a run an older lol began says what is unknown, not zero", "[e2e]") {
    const auto model = priced_model(
        {{writes("w1", "one.txt")}, {writes("w2", "two.txt")}, {writes("w3", "three.txt")}});
    Repl repl{model};
    REQUIRE(ran(repl, {"-p", "--max-turns", "1", "make files"}).exit.code == 3);
    {
        // As v1.2.1 writes the row.
        auto db = open_db(repl);
        REQUIRE(db.raw().exec("UPDATE sessions SET run_json = "
                              "json_remove(run_json, '$.run.so_far')") == 1);
    }
    const auto again = ran(repl, {"-p", "-c", "--max-turns", "1", "go on"});
    INFO(show(again));
    CHECK(again.out.contains(" · $1.62 · 162 tok"));
    CHECK(again.out.contains("under an older lol"));
    // Still so after another stop, which adds up what this lol did.
    const auto third = ran(repl, {"-p", "-c", "--max-turns", "1", "go on"});
    INFO(show(third));
    CHECK(third.out.contains(" · $3.24 · 324 tok"));
    CHECK(third.out.contains("two.txt, three.txt (+2 −0, 2 files)"));
    CHECK(third.out.contains("under an older lol"));
}

TEST_CASE("e2e: a run taken up under --max-cost says what it cost before", "[e2e]") {
    const auto model = priced_model(
        {{writes("w1", "one.txt")}, {writes("w2", "two.txt")}, {writes("w3", "three.txt")}});
    Repl repl{model};
    const auto first = ran(repl, {"-p", "--max-turns", "1", "--max-cost", "3", "make files"});
    INFO(show(first));
    REQUIRE(first.exit.code == 3);
    CHECK_FALSE(first.err.contains("cost $"));

    const auto second = ran(repl, {"-p", "-c", "--max-turns", "1", "--max-cost", "3", "go on"});
    INFO(show(second));
    CHECK(second.err.contains("cost $1.62 before now; --max-cost counts only what this lol "
                              "spends: up to $3.00 more"));
    CHECK(second.out.contains(" · $3.24")); // over 3 in all, and not over this lol's

    const auto json =
        ran(repl, {"-p", "-c", "--json", "--max-turns", "1", "--max-cost", "3", "go on"});
    INFO(show(json));
    CHECK(json.out.contains(R"({"t":"notice","text":"This run cost $3.24 before)"));
}

TEST_CASE("e2e: the prompt of a run taken up again shows what all of it cost", "[e2e]") {
    const Gate gate{"", "step"};
    const auto model = priced_model({{writes("w1", "one.txt")},
                                     {Call{"b1", "bash", gate.bash()}},
                                     {Say{report("BUILT")}},
                                     {Say{report("ANOTHER")}}});
    Repl repl{model};
    REQUIRE(ran(repl, {"-p", "--max-turns", "1", "make two files"}).exit.code == 3);

    const Gate here{repl.root(), "step"};
    repl.start({"-c"}); // a cap stopped it: it waits for a line
    INFO(repl.out());
    repl.type("/status");
    CHECK(repl.shows("session 162 tok · $1.62"));
    repl.type("/usage");
    CHECK(repl.shows(" session  162 tok · $1.62"));
    CHECK(repl.shows(" of that  0 tok  since it was opened here"));
    repl.mark();
    repl.type("go on");
    REQUIRE(repl.reaches(here));
    // One reply before the stop, one after it. It wrote a file, so the flight map has the numbers.
    CHECK(repl.shows(" · 324 tok · ~$3.24"));
    repl.type("/usage");
    CHECK(repl.shows(" session  324 tok · $3.24"));
    CHECK(repl.shows(" of that  162 tok · $1.62"));
    here.open();
    REQUIRE(repl.done());
    CHECK(repl.shows(" · $6.48 · 648 tok")); // the report's row, with the last reply and the judge
    CHECK(repl.shows(" · 648 tok · $6.48")); // and the prompt's under it
    repl.mark();
    repl.type("say hello"); // a run of its own, which adds to what the session cost
    REQUIRE(repl.shows("ANOTHER"));
    REQUIRE(repl.done());
    CHECK(repl.shows(" · 810 tok · $8.10"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a session taken up through /resume shows its cost, and /clear starts at zero",
          "[e2e]") {
    const auto model = priced_model({{Say{"FIRST"}}});
    Repl repl{model};
    REQUIRE(ran(repl, {"-p", "say something"}).exit.code == 0);
    repl.start();
    INFO(repl.out());
    REQUIRE(repl.shows("0 tok"));
    repl.mark();
    repl.type("/resume 1");
    CHECK(repl.shows(" · 324 tok · $3.24")); // one reply and the judge
    repl.mark();
    repl.type("/clear");
    CHECK(repl.shows(" · 0 tok"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a cost that was lol's estimate once is still one when the session is opened again",
          "[e2e]") {
    const auto model = priced_model({{Say{"FIRST"}}, {Say{"SECOND"}}});
    Repl repl{model};
    REQUIRE(ran(repl, {"-p", "say something"}).exit.code == 0);
    {
        // Killed: a reply that was under way then was billed, and nobody told lol how much.
        auto db = open_db(repl);
        REQUIRE(db.raw().exec("UPDATE sessions SET status = 'active'") == 1);
    }
    REQUIRE(ran(repl, {"-p", "-c", "say more"}).exit.code == 0); // and this one ends as it should
    repl.start({"-c"});
    INFO(repl.out());
    CHECK(repl.shows(" · ~$6.48"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: --json counts one lol's own work, and done.measured the whole run", "[e2e]") {
    const auto model = priced_model({{writes("w1", "one.txt")}, {writes("w2", "two.txt")}});
    Repl repl{model};
    REQUIRE(ran(repl, {"-p", "--max-turns", "1", "make files"}).exit.code == 3);
    const auto json = ran(repl, {"-p", "-c", "--json", "--max-turns", "1", "go on"});
    INFO(show(json));
    CHECK(json.out.contains(R"({"t":"status","tokens":162,"tokens_subs":0,"cost_usd":1.62)"));
    CHECK(json.out.contains(R"("tokens":324,"tokens_subs":0,"cost_usd":3.24)"));
}

TEST_CASE("e2e: news between two halves of a run costs its report neither of them", "[e2e]") {
    const Gate gate{"", "agent"};
    auto model = priced_model(
        {{writes("w1", "one.txt"),
          Call{"t1",
               "task",
               R"({"role":"worker","prompt":"AGENT-A","why":"test","background":true})"}},
         {Say{"HEARD-IT"}},
         {writes("w2", "two.txt")},
         {Say{report("BUILT")}}});
    model.refuses_once(1, "no such thing"); // the run fails, and its worker works on
    model.agent("AGENT-A", {{Call{"a0", "bash", gate.bash()}}, {Say{"A-REPORT"}}});
    Repl repl{model};
    const Gate here{repl.root(), "agent"};
    repl.start({"/goal make two files"});
    REQUIRE(repl.shows("no such thing"));
    REQUIRE(repl.reaches(here));
    repl.mark();
    here.open();
    REQUIRE(repl.shows("HEARD-IT")); // a run of its own, about the worker's report
    REQUIRE(repl.done());            // over: a line typed before that would be told to it
    repl.mark();
    repl.type("go on");
    REQUIRE(repl.done());
    INFO(repl.since());
    CHECK(repl.shows("one.txt, two.txt (+2 −0, 2 files)"));
    CHECK(repl.shows("$11.34 · 1.1k tok (subs 324)")); // main 4, worker 2, judge 1
    CHECK_FALSE(repl.since().contains("lol was killed"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: what a line typed into a run on news did is in the open run's report", "[e2e]") {
    const Gate agent{"", "agent"};
    const Gate news{"", "news"};
    auto model = priced_model(
        {{writes("w1", "one.txt"),
          Call{"t1",
               "task",
               R"({"role":"worker","prompt":"AGENT-A","why":"test","background":true})"}},
         {Call{"n1", "bash", news.bash()}},
         {writes("w2", "two.txt")},
         {Say{report("HEARD-IT")}},
         {Say{report("BUILT")}}});
    model.refuses_once(1, "no such thing");
    model.agent("AGENT-A", {{Call{"a0", "bash", agent.bash()}}, {Say{"A-REPORT"}}});
    Repl repl{model};
    const Gate agent_here{repl.root(), "agent"};
    const Gate news_here{repl.root(), "news"};
    repl.start({"/goal make two files"});
    REQUIRE(repl.shows("no such thing"));
    REQUIRE(repl.reaches(agent_here));
    repl.mark();
    agent_here.open();
    REQUIRE(repl.reaches(news_here)); // the run on news is at work
    repl.type("the second file too");
    REQUIRE(repl.shows("queued"));
    news_here.open();
    REQUIRE(repl.shows("HEARD-IT"));
    REQUIRE(repl.done());
    repl.mark();
    repl.type("go on"); // with the run that is still open
    REQUIRE(repl.done());
    CHECK(repl.shows("one.txt, two.txt (+2 −0, 2 files)"));
    CHECK(repl.shows("$12.96 · 1.3k tok (subs 324)")); // main 5, worker 2, judge 1
    CHECK(repl.quit());
}

TEST_CASE("e2e: what lol counts as spent and what lol.db sums up are the same", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "task", R"({"role":"worker","prompt":"AGENT-A","why":"test"})"}},
                {Say{report("BUILT")}}});
    model.agent("AGENT-A", {{writes("w1", "one.txt")}, {Say{"A-REPORT"}}});
    model.judge({ScriptedModel::met()});
    model.priced(10'000);
    Repl repl{model};
    const auto done = ran(repl, {"-p", "make a file"});
    INFO(show(done));
    REQUIRE(done.exit.code == 0);
    CHECK(done.err.contains(" · $8.10 · 810 tok (subs 324)\n")); // main 2, worker 2, judge 1
    auto db = open_db(repl);
    SQLite::Statement sum(db.raw(),
                          "SELECT SUM(tokens_in + tokens_out + tokens_cached), SUM(cost_usd), "
                          "COUNT(DISTINCT session_id) FROM usage");
    REQUIRE(sum.executeStep());
    CHECK(sum.getColumn(0).getInt64() == 810);
    CHECK(std::format("{:.2f}", sum.getColumn(1).getDouble()) == "8.10");
    CHECK(sum.getColumn(2).getInt() == 1);
}
