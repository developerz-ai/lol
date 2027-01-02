#include "lol/agent/judge.hpp"
#include "lol/app/run_board.hpp"
#include "lol/ui/format.hpp"

#include "support/app_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;

namespace {

struct Rig {
    std::chrono::steady_clock::time_point now{};
    app::test::FactsRig files{};
    std::shared_ptr<RunFacts> facts = files.facts;
    RunBoard board{facts,
                   [](std::string_view model, const provider::Usage&) {
                       return model == "p/priced" ? std::optional{0.5} : std::nullopt;
                   },
                   [](std::string_view model) -> RunBoard::Served {
                       return model == "work.router/openai/gpt-6.2-sol"
                                  ? RunBoard::Served{.window = 400'000, .by = "sub"}
                                  : RunBoard::Served{};
                   },
                   [this] { return now; }};

    void tool(std::string_view agent,
              std::string name,
              std::string_view args,
              std::string text,
              bool error = false) {
        const auto c = files.start(agent, std::move(name), boost::json::parse(args).as_object());
        board.on_tool(agent, c);
        files.end(agent, c, text, error);
        board.on_tool_result(agent,
                             {.call_id = c.id, .content = std::move(text), .is_error = error});
        facts->look({}); // as the session does when a run ends
    }

    void todo(std::string_view items) {
        tool("main", "todo", R"({"items":)" + std::string{items} + "}", "ok");
    }

    void edit(std::string_view path) {
        tool("main", "edit", R"({"path":")" + std::string{path} + "\"}", "ok: 1 edits, +2 −1");
    }

    void bash(std::string_view command, std::string text) {
        tool("main", "bash", R"({"command":")" + std::string{command} + "\"}", std::move(text));
    }

    void queued(int number) {
        tool("main",
             "pr_write",
             R"({"action":"merge"})",
             std::format("PR #{} queued to merge (state OPEN) at head abc", number));
    }

    void merged(int number) {
        tool("main",
             "pr_write",
             R"({"action":"merge"})",
             std::format("PR #{} merged: merge sha abc", number));
    }

    void write(std::string_view path) {
        tool("main", "write", R"({"path":")" + std::string{path} + "\"}", "wrote 3 lines to it");
    }

    [[nodiscard]] std::string stages() {
        std::string out;
        for (const auto& s : board.view({}, std::nullopt).stages) {
            constexpr std::string_view kMarks = " *+"; // ahead, active, done
            out += s.name + kMarks[static_cast<std::size_t>(s.state)] + ' ';
        }
        return out;
    }
};

} // namespace

TEST_CASE("app board: what is not known is left out", "[app]") {
    Rig r;
    r.board.begin("why is it slow?", "", {});
    r.bash("grep -r slow src", "exit=0 (3 ms)");
    const auto v = r.board.view({.tokens = 12, .cost_usd = std::nullopt}, std::nullopt);
    CHECK(v.stages.empty()); // a question builds nothing: no map
    CHECK_FALSE(v.eta);
    CHECK_FALSE(v.cost.usd);
    CHECK_FALSE(v.cost.projected_usd);
    CHECK(v.prs_opened == 0);
    CHECK(v.total == 0);
    CHECK_FALSE(v.compacting);
    CHECK(r.board.rows().empty());
    const auto report = r.board.report("done", {.tokens = 12, .cost_usd = {}});
    CHECK(report.changed.empty());
    CHECK(report.verified.empty());
    CHECK(report.prs.empty());
}

TEST_CASE("app board: stages follow from files and PRs", "[app]") {
    Rig r;
    r.board.begin("add auth", "", {});
    r.write("docs/plans/2026/12/16/101-auth/overview.md");
    CHECK(r.stages() == "plan* build  ship  ");
    r.bash("gh pr create --fill", "exit=0 (9 ms)\nhttps://github.com/o/r/pull/1");
    CHECK(r.stages() == "plan+ merged* build  ship  ");
    r.queued(1);
    CHECK(r.stages() == "plan+ merged* build  ship  ");
    r.merged(1);
    CHECK(r.stages() == "plan+ merged+ build  ship  ");
    r.edit("src/auth.cpp");
    CHECK(r.stages() == "plan+ merged+ build* ship  ");
    r.bash("gh pr create --fill", "exit=0 (9 ms)\nhttps://github.com/o/r/pull/2");
    CHECK(r.stages() == "plan+ merged+ build* ship* ");
    r.merged(2);
    CHECK(r.stages() == "plan+ merged+ build+ ship+ ");
    CHECK(r.board.view({}, std::nullopt).prs_merged == 2);

    r.facts->begin({});
    r.board.begin("docs/plans/x", "feature", {});
    r.edit("docs/plans/x/status.yml"); // keeping a plan true is not planning
    CHECK(r.stages() == "build* ship  ");
    r.facts->begin({});
    r.board.begin("price page", "planx", {});
    CHECK(r.stages() == "plan* ");
}

TEST_CASE("app board: a plain line promises nothing: no map, no ETA, no cost to come", "[app]") {
    Rig r;
    CHECK(r.board.view({}, std::nullopt).plain); // a frame before the first run begins
    r.board.begin("rename it", "", {}, {}, /*plain=*/true);
    r.todo(R"([{"text":"a","status":"in_progress"},{"text":"b"},{"text":"c"},{"text":"d"}])");
    r.now += 10min;
    r.edit("src/a.cpp");
    r.todo(R"([{"text":"a","status":"done"},{"text":"b"},{"text":"c"},{"text":"d"}])");
    const auto v = r.board.view({.tokens = 12, .cost_usd = 2.0}, std::nullopt);
    CHECK(v.plain);
    CHECK(v.stages.empty());
    CHECK_FALSE(v.eta.has_value());
    CHECK_FALSE(v.cost.projected_usd.has_value());
    CHECK((v.done == 1 && v.total == 4)); // what it did is told all the same
    CHECK(r.board.report("done", {}).changed ==
          std::vector<std::string>{"src/a.cpp (+2 −1, 1 file)"});
    r.board.stop();
    r.board.begin("build it", "goal", {});
    CHECK_FALSE(r.board.view({}, std::nullopt).plain);
    r.board.stop(); // and one before the next run, which may be a plain line
    CHECK(r.board.view({}, std::nullopt).plain);
}

TEST_CASE("app board: a run that goes on has its PRs before its first tool result", "[app]") {
    Rig r;
    r.facts->begin({}, {{.number = 4, .state = "open"}, {.number = 5, .state = "merged"}});
    r.board.begin("g", "feature", {});
    CHECK(r.board.report("stopped", {}).prs.size() == 2);
    CHECK(r.board.view({}, std::nullopt).prs_merged == 1);
    CHECK(r.board.pulse_state().prs.size() == 2);
}

TEST_CASE("app board: a PR that GitHub merges later is merged once a look says so", "[app]") {
    Rig r;
    r.board.begin("g", "feature", {});
    r.bash("gh pr create --fill", "exit=0 (9 ms)\nhttps://github.com/o/r/pull/7");
    r.queued(7);
    CHECK(r.board.view({}, std::nullopt).prs_merged == 0);
    CHECK(r.board.report("done", {}).prs.at(0).state == "open");
    r.tool("main",
           "pr",
           R"({"pr":7})",
           "verdict: merged\npr: #7 (MERGED) https://x/pull/7\nhead: abc");
    const auto prs = r.board.report("done", {}).prs;
    REQUIRE(prs.size() == 1);
    CHECK(prs[0].number == 7);
    CHECK(prs[0].state == "merged");
}

TEST_CASE("app board: a PR closed without a merge is not open", "[app]") {
    Rig r;
    r.facts->begin({},
                   {{.number = 4, .state = "open"},
                    {.number = 5, .state = "merged"},
                    {.number = 6, .state = "closed"},
                    {.number = 7, .state = "asked to merge"}}); // by an earlier lol
    r.board.begin("g", "feature", {});
    CHECK(r.board.prs_open() == 2);
    CHECK(r.board.view({}, std::nullopt).prs_opened == 4); // `PRs 1/4`: all of the run's
}

TEST_CASE("app board: a PR that a line hides is listed, never missed", "[app]") {
    using Rows = std::vector<std::string>;
    Rig r;
    r.board.begin("g", "", {});
    r.bash("u=$(gh pr create --fill)", "exit=0 (9 ms)");
    r.bash("gh pr create --fill > url; cat log", "exit=0 (9 ms)");
    const auto report = r.board.report("done", {});
    CHECK(report.prs.empty());
    CHECK(report.unknown == Rows{"which PR was opened: u=$(gh pr create --fill)",
                                 "whether a PR was opened: gh pr create --fill > url; cat log"});
}

TEST_CASE("app board: a PR of another repo is told with its repo", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.bash("gh pr create --fill -R team/other",
           "exit=0 (9 ms)\nhttps://github.com/team/other/pull/9");
    r.bash("cd /elsewhere && gh pr create --fill",
           "exit=0 (9 ms)\nhttps://github.com/team/lib/pull/3");
    const auto prs = r.board.report("done", {}).prs;
    REQUIRE(prs.size() == 2);
    CHECK(prs[0].repo == "team/other");
    CHECK(prs[0].number == 9);
    CHECK(prs[0].state == "open");
    CHECK(prs[1].repo == "team/lib");
    CHECK(prs[1].number == 3);
    CHECK(prs[1].state == "open");
}

TEST_CASE("app board: pace, ETA and the projected cost come from finished items", "[app]") {
    Rig r;
    r.board.begin("g", "feature", {.tokens = 100, .cost_usd = 1.0});
    r.todo(R"([{"text":"a","status":"in_progress"},{"text":"b","status":"pending"},)"
           R"({"text":"c","status":"pending"},{"text":"d","status":"pending"}])");
    r.now += 10min;
    CHECK_FALSE(r.board.view({}, std::nullopt).eta);
    r.todo(R"([{"text":"a","status":"done"},{"text":"b","status":"in_progress"},)"
           R"({"text":"c","status":"pending"},{"text":"d","status":"pending"}])");
    const auto v = r.board.view({.tokens = 500, .cost_usd = 2.0}, std::nullopt);
    CHECK(v.done == 1);
    CHECK(v.total == 4);
    CHECK(v.eta.value_or(0s) + v.eta_range.value_or(0s) == 50min); // one may be three times as big
    CHECK(v.cost.projected_usd == 5.0); // $1 before the run + $1 for a quarter of it
    r.board.set_eta(20min);             // a pulse said so
    r.now += 5min;
    CHECK(r.board.view({}, std::nullopt).eta == 15min);
    CHECK(r.board.pulse_state().finished ==
          std::vector<std::pair<std::string, std::chrono::seconds>>{{"a", 10min}});
}

TEST_CASE("app board: an agent's cost is blank once one reply of it has no price", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "p/priced", {});
    r.board.on_usage("worker:1", "p/priced", {.in = 10});
    CHECK(r.board.rows().at(0).cost_usd == 0.5);
    r.board.on_usage("worker:1", "p/free", {.in = 10});
    r.board.on_usage("worker:1", "p/priced", {.in = 10});
    CHECK_FALSE(r.board.rows().at(0).cost_usd); // a part never passes for the whole

    r.board.begin("next", "", {}); // counts from here
    r.board.on_usage("worker:1", "p/priced", {.in = 10});
    CHECK(r.board.rows().at(0).cost_usd == 0.5);
}

TEST_CASE("app board: agents, their tokens and their end", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "p/priced", {});
    r.tool("worker:1", "bash", R"({"command":"make test"})", "exit=0 (3 ms)");
    r.board.on_usage("worker:1", "p/priced", {.in = 10, .out = 5, .cache_read = 100});
    r.board.on_usage("main", "p/free", {.in = 7, .out = 1});
    r.now += 3min;
    auto rows = r.board.rows();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].action == "finishing"); // its last reply made no call
    CHECK(rows[0].tokens == 115);
    CHECK(rows[0].cost_usd == 0.5);
    CHECK(rows[0].elapsed == 3min);
    const auto v = r.board.view({.tokens = 123, .cost_usd = {}}, 10);
    CHECK(v.tokens_subs == 115);
    CHECK(v.models == std::vector<std::string>{"free", "priced"});
    CHECK_FALSE(v.compacting); // main holds 8 of 10
    CHECK(r.board.view({}, 8).compacting);

    r.board.on_agent("worker:1", "worker", agent::AgentPhase::failed, "p/priced", {});
    r.now += 1min;
    rows = r.board.rows(true);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].name == "main");
    CHECK_FALSE(rows[0].cost_usd);
    CHECK(rows[1].state == ui::AgentState::failed);
    CHECK(rows[1].elapsed == 3min); // its clock stopped
}

namespace {

// `180s bash make test`: what a row says of now, and for how long.
std::string now_of(const Rig& r, std::size_t row = 0) {
    const auto rows = r.board.rows(true);
    return std::format("{}s {}", rows.at(row).step.count(), rows.at(row).action);
}

provider::ToolCall call_of(std::string id, std::string name, std::string_view args) {
    provider::ToolCall call;
    call.id = std::move(id);
    call.name = std::move(name);
    call.args = boost::json::parse(args).as_object();
    return call;
}

} // namespace

TEST_CASE("app board: a row says what its agent does now, not what it did last", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.now += 2s;
    CHECK(now_of(r) == "2s thinking"); // no word of the reply yet
    r.board.on_text("main", "I run ");
    r.now += 1s;
    r.board.on_text("main", "the gate.");
    CHECK(now_of(r) == "1s writing");
    r.board.on_usage("main", "m", {.out = 5});
    r.board.on_tool("main", call_of("c1", "bash", R"({"command":"heavy bin/check"})"));
    r.now += 3min;
    CHECK(now_of(r) == "180s bash heavy bin/check");
    r.board.on_tool_result("main", {.call_id = "c1", .content = "exit=0 (3 min)"});
    r.now += 4s;
    CHECK(now_of(r) == "4s thinking");
    r.board.on_text("main", "Half a reply");
    r.board.on_restart("main");
    CHECK(now_of(r) == "0s thinking");
    r.now += 9s;
    r.board.on_compact("main", 100, 10);
    CHECK(now_of(r) == "0s thinking");
    CHECK(r.board.rows(true).at(0).elapsed == r.board.view({}, std::nullopt).elapsed);

    // A subagent's row tells the same.
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "m", {});
    CHECK(now_of(r, 1) == "0s thinking");
    r.board.on_tool("worker:1", call_of("c1", "read", R"({"path":"a.cpp"})"));
    CHECK(now_of(r, 1) == "0s read a.cpp");
    r.board.on_tool_result("worker:1", {.call_id = "c1", .content = "1 int a;"});
    r.now += 30s;
    CHECK(now_of(r, 1) == "30s thinking");
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::done, "m", {});
    r.now += 30s;
    CHECK(now_of(r, 1) == "0s done"); // over: nothing takes any longer
}

TEST_CASE("app board: of a batch the call shows that still runs, the longest first", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_tool("main", call_of("c1", "bash", R"({"command":"make a"})"));
    r.now += 5s;
    r.board.on_tool("main", call_of("c2", "bash", R"({"command":"make b"})"));
    r.now += 5s;
    CHECK(now_of(r) == "10s bash make a");
    r.board.on_tool_result("main", {.call_id = "c1", .content = "exit=0 (10 s)"});
    CHECK(now_of(r) == "5s bash make b");
    r.board.on_tool_result("main", {.call_id = "c2", .content = "exit=0 (5 s)"});
    CHECK(now_of(r) == "0s thinking");
    // An Esc cut the batch off; the run that goes on asks anew.
    r.board.on_tool("main", call_of("c3", "bash", R"({"command":"make c"})"));
    r.board.stop();
    r.now += 1h;
    r.board.go_on();
    r.now += 1s;
    CHECK(now_of(r) == "1s thinking");
}

TEST_CASE("app board: main's row says whom it waits for once its turn ended", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    for (const auto* name : {"worker:a", "worker:b"}) {
        r.board.on_agent(name, "worker", agent::AgentPhase::start, "m", {});
    }
    CHECK(now_of(r) == "0s thinking"); // they work, and so does main
    r.board.on_usage("main", "m", {.out = 5});
    r.now += 20s;
    CHECK(now_of(r) == "20s waiting for 2 agents");
    CHECK(r.board.rows(true).at(0).state == ui::AgentState::waiting);
    r.board.on_agent("worker:a", "worker", agent::AgentPhase::done, "m", {});
    CHECK(now_of(r) == "20s waiting for worker:b");
    r.board.on_mail("worker:a", "main", "finished (worker:b still at work):\n…");
    r.now += 1s;
    CHECK(now_of(r) == "1s thinking"); // the report woke it
    CHECK(r.board.rows(true).at(0).state == ui::AgentState::working);
    r.board.on_usage("main", "m", {.out = 5});
    r.board.on_mail("main", "worker:b", "say when"); // its own mail wakes nobody but worker:b
    CHECK(now_of(r) == "0s waiting for worker:b");
    r.board.on_mail("worker:b", "all", "the port is 8080");
    CHECK(now_of(r) == "0s thinking");
}

TEST_CASE("app board: with nobody else at work the judge has it, and then main again", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_usage("main", "m", {.out = 5});
    CHECK(now_of(r) == "0s finishing"); // its turn is over
    r.board.on_judging("m");
    r.now += 12s;
    CHECK(now_of(r) == "12s judge");
    CHECK(r.board.rows(true).at(0).state == ui::AgentState::working);
    r.board.on_judge({.met = false, .gaps = {"no test"}});
    r.now += 1s;
    CHECK(now_of(r) == "1s thinking"); // about the gap
    r.board.on_usage("main", "m", {.out = 5});
    r.board.on_judging("m");
    r.board.on_judge({.met = false, .gaps = {}, .wait = true}); // for what still runs
    CHECK(now_of(r) == "0s waiting for a command");
    r.now += 60s;
    r.board.on_ask("judge", "m"); // no row of the board
    CHECK(now_of(r) == "60s waiting for a command");
    r.board.on_ask("main", "m"); // its end, or a line of the user's, woke main
    CHECK(now_of(r) == "0s thinking");
    r.board.on_judge({.met = true, .gaps = {}});
    CHECK(now_of(r) == "0s finishing");
}

TEST_CASE("app board: a command in the background may be what a finished turn waits for", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_tool("main", call_of("c1", "bash", R"({"command":"heavy bin/check"})"));
    r.board.on_tool_result(
        "main", {.call_id = "c1", .content = "task bg_1 started (pgid 7); a reminder arrives"});
    CHECK(now_of(r) == "0s thinking");
    r.board.on_usage("main", "m", {.out = 5});
    CHECK(now_of(r) == "0s waiting for a command");
    r.board.on_agent("worker:a", "worker", agent::AgentPhase::start, "m", {});
    CHECK(now_of(r) == "0s waiting for worker:a");
    r.board.on_tool("worker:a", call_of("c1", "pr", R"({"action":"wait","pr":7})"));
    r.board.on_tool_result("worker:a", {.call_id = "c1", .content = "task pr_1 waits on PR #7; …"});
    r.board.on_usage("worker:a", "m", {.out = 5});
    CHECK(now_of(r, 1) == "0s waiting for a command");

    r.board.begin("next", "", {}); // counts only what it starts itself
    r.board.on_usage("main", "m", {.out = 5});
    r.board.on_agent("worker:a", "worker", agent::AgentPhase::done, "m", {});
    CHECK(now_of(r) == "0s finishing");
}

TEST_CASE("app board: after a merge main waits for the checks of the branch it went into",
          "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    const auto merge = [&r](std::string_view who, std::string_view base) {
        r.board.on_tool(who, call_of("c1", "pr_write", R"({"action":"merge","pr":7})"));
        r.board.on_tool_result(
            who,
            {.call_id = "c1",
             .content = std::format("PR #7 merged: merge sha abc (head d1e2 via squash)\nurl\nlol "
                                    "watches what abc runs on {} now: red wakes main, green says "
                                    "nothing. Go on, and never poll it",
                                    base)});
    };
    SECTION("its own merge") {
        merge("main", "main");
        r.board.on_usage("main", "m", {.out = 5});
        CHECK(now_of(r) == "0s waiting for main's checks");
        r.board.on_judging("m");
        r.board.on_judge({.met = false, .gaps = {}, .wait = true}); // no word of what it waits for
        CHECK(now_of(r) == "0s waiting for main's checks");
        r.board.on_judge({.met = true, .gaps = {}});
        CHECK(now_of(r) == "0s finishing");
    }
    SECTION("a worker's: its red wakes main, and the worker is done") {
        r.board.on_agent("worker:a", "worker", agent::AgentPhase::start, "m", {});
        merge("worker:a", "release/2.x");
        r.board.on_usage("worker:a", "m", {.out = 5});
        CHECK(now_of(r, 1) == "0s finishing");
        r.board.on_agent("worker:a", "worker", agent::AgentPhase::done, "m", {});
        r.board.on_usage("main", "m", {.out = 5});
        CHECK(now_of(r) == "0s waiting for release/2.x's checks");
    }
    SECTION("a command that it starts after that is what it waits for then") {
        merge("main", "main");
        r.board.on_tool("main", call_of("c2", "bash", R"({"command":"make test"})"));
        r.board.on_tool_result("main",
                               {.call_id = "c2", .content = "task bg_1 started (pgid 7); …"});
        r.board.on_usage("main", "m", {.out = 5});
        CHECK(now_of(r) == "0s waiting for a command");
    }
    SECTION("a merge that nobody watches") {
        r.board.on_tool("main", call_of("c1", "pr_write", R"({"action":"merge","pr":7})"));
        r.board.on_tool_result("main", {.call_id = "c1", .content = "PR #7 queued to merge"});
        r.board.on_usage("main", "m", {.out = 5});
        CHECK(now_of(r) == "0s finishing");
    }
}

TEST_CASE("app board: a PR that lol opened has its title, one it did not open has none", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.tool("main", "pr_write", R"({"action":"create","title":"No body"})", "gh failed", true);
    CHECK(r.board.pull_requests().empty());
    r.tool("worker:a",
           "pr_write",
           R"({"action":"create","title":"Fix cart","body":"b"})",
           "created PR #7 https://github.com/acme/shop/pull/7");
    r.merged(9);
    const auto prs = r.board.pull_requests();
    REQUIRE(prs.size() == 2);
    CHECK(prs[0].title == "Fix cart");
    CHECK(prs[0].url == "https://github.com/acme/shop/pull/7");
    CHECK(prs[1].title.empty());
    CHECK(r.board.report("done", {}).prs == prs);
}

TEST_CASE("app board: a command goes on while the provider is away; who asks it waits", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "zai/glm", {});
    r.board.on_agent("worker:2", "worker", agent::AgentPhase::start, "zai/glm", {});
    r.board.on_usage("main", "zai/glm", {.out = 5});
    r.board.on_tool("worker:1", call_of("c1", "bash", R"({"command":"make"})"));
    r.now += 1min;
    const auto check = [&](std::string_view why) {
        CHECK(now_of(r) == "60s waiting for 2 agents");
        CHECK(now_of(r, 1) == "60s bash make");
        CHECK(r.board.rows()[0].state == ui::AgentState::working);
        CHECK(now_of(r, 2).starts_with("0s " + std::string{why})); // its words tell since when
        CHECK(r.board.rows()[1].state == ui::AgentState::waiting);
    };
    r.board.on_wait("zai", std::chrono::system_clock::now(), "503");
    check("waiting for zai since ");
    r.board.on_wait_over("zai", true);
    r.board.on_park({.until = std::chrono::system_clock::now() + 1h, .model = "zai/glm"});
    check("waiting: out of fuel until ");
}

TEST_CASE("app board: a background agent goes on into the next run, counted from there", "[app]") {
    Rig r;
    r.board.begin("one", "", {});
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "m", {});
    r.board.on_agent("explore:1", "explore", agent::AgentPhase::start, "m", {});
    r.board.on_agent("explore:1", "explore", agent::AgentPhase::done, "m", {});
    r.board.on_usage("worker:1", "m", {.in = 50});
    r.now += 1min;
    r.board.begin("two", "", {});
    const auto rows = r.board.rows();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].name == "worker:1");
    CHECK(rows[0].elapsed == 1min);
    CHECK(rows[0].tokens == 0);
}

TEST_CASE("app board: parked agents wait until the fuel is back", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "m", {});
    r.board.on_park({.until = std::chrono::system_clock::now() - 1s, .model = "m"});
    CHECK(r.board.view({}, std::nullopt).resumes_at.empty());
    r.board.on_park({.until = std::chrono::system_clock::now() + 1h, .model = "m"});
    CHECK_FALSE(r.board.view({}, std::nullopt).resumes_at.empty());
    CHECK(r.board.rows()[0].state == ui::AgentState::waiting);
    // The user topped up and wrote: a run at work again said "resumes 16:40" until that time.
    r.board.on_unpark();
    CHECK(r.board.view({}, std::nullopt).resumes_at.empty());
    CHECK(r.board.rows()[0].state == ui::AgentState::working);
}

TEST_CASE("app board: each agent waits for its own model, and the line for none that nobody asks",
          "[app]") {
    // Two plans were spent, and every row said when the second one is back; with another model
    // picked, the status line went on about the first for days.
    Rig r;
    const auto now = std::chrono::system_clock::now();
    r.board.begin("g", "", {});
    r.board.on_ask("main", "p/main");
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "zai/glm", {});
    r.board.on_agent("worker:2", "worker", agent::AgentPhase::start, "minimax/m4", {});
    r.board.on_agent("worker:3", "worker", agent::AgentPhase::start, "p/main", {});
    r.board.on_park({.until = now + 20min, .model = "zai/glm"});
    r.board.on_park({.until = now + 40min, .model = "minimax/m4"});
    const auto rows = r.board.rows();
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].action.ends_with(ui::show::clock_hm(now + 20min)));
    CHECK(rows[1].action.ends_with(ui::show::clock_hm(now + 40min)));
    CHECK(rows[2].state == ui::AgentState::working);
    CHECK(r.board.view({}, std::nullopt).resumes_at == ui::show::clock_hm(now + 20min));
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::failed, "zai/glm", {});
    CHECK(r.board.view({}, std::nullopt).resumes_at == ui::show::clock_hm(now + 40min));
    r.board.on_ask("worker:2", "p/main");
    CHECK(r.board.view({}, std::nullopt).resumes_at.empty());
    // The judge waits for its own as well: not for what a cancelled worker asked.
    r.board.on_judging("p/judge");
    CHECK(r.board.view({}, std::nullopt).resumes_at.empty());
    r.board.on_park({.until = now + 50min, .model = "p/judge"});
    CHECK(r.board.view({}, std::nullopt).resumes_at == ui::show::clock_hm(now + 50min));
}

TEST_CASE("app board: the agents of a provider that is down wait for it, the others go on",
          "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "zai/glm", {});
    r.board.on_agent("worker:2", "worker", agent::AgentPhase::start, "openrouter/x/glm", {});
    r.board.on_wait("openrouter", std::chrono::system_clock::now(), "503");
    CHECK(r.board.view({}, std::nullopt).waits_for.starts_with("openrouter since "));
    CHECK(r.board.rows()[0].state == ui::AgentState::working);
    CHECK(r.board.rows()[1].state == ui::AgentState::waiting);
    CHECK(r.board.rows()[1].action.starts_with("waiting for openrouter since "));
    r.board.on_wait_over("openrouter", true);
    CHECK(r.board.view({}, std::nullopt).waits_for.empty());
    CHECK(r.board.rows()[1].state == ui::AgentState::working);
}

TEST_CASE("app board: main waits for the provider it asks first, before any reply too", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_ask("main", "openrouter/x/glm");
    CHECK(r.board.rows(true)[0].model == "openrouter/x/glm"); // known before it has answered
    CHECK_FALSE(r.board.view({}, std::nullopt).stalled);
    r.board.on_wait("openrouter", std::chrono::system_clock::now(), "503");
    CHECK(r.board.rows(true)[0].state == ui::AgentState::waiting);
    CHECK(r.board.rows(true)[0].action.starts_with("waiting for openrouter since "));
    CHECK(r.board.view({}, std::nullopt).stalled); // nobody works: no spinner
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::start, "zai/glm", {});
    CHECK_FALSE(r.board.view({}, std::nullopt).stalled);
    r.board.on_agent("worker:1", "worker", agent::AgentPhase::done, "zai/glm", {});

    // A stand-in answered last; what is down is still the one it asks first.
    r.board.on_wait_over("openrouter", true);
    r.board.on_usage("main", "zai/glm", {.out = 5});
    r.board.on_ask("main", "openrouter/x/glm");
    CHECK(r.board.rows(true)[0].model == "zai/glm");
    r.board.on_wait("openrouter", std::chrono::system_clock::now(), "503");
    CHECK(r.board.rows(true)[0].action.starts_with("waiting for openrouter since "));
    r.board.on_text("main", "so"); // a stand-in answers after all
    CHECK(now_of(r) == "0s writing");
}

TEST_CASE("app board: a pause stops the clock, and the run goes on with its facts", "[app]") {
    Rig r;
    r.board.begin("g", "feature", {});
    r.edit("src/a.cpp");
    r.now += 5min;
    r.board.stop();
    r.now += 1h;
    CHECK(r.board.view({}, std::nullopt).elapsed == 5min);
    r.board.go_on();
    r.now += 2min;
    CHECK(r.board.view({}, std::nullopt).elapsed == 7min);
    CHECK(r.board.report("done", {}).changed.size() == 1);
}

TEST_CASE("app board: the report says what was measured, and checks of an older tree are gone",
          "[app]") {
    Rig r;
    r.board.begin("g", "", {.tokens = 100, .cost_usd = 1.0});
    r.bash("make test", "exit=0 (3 ms)");
    r.edit("src/a.cpp");
    // It checked an older tree: said, but never as if it had checked this one.
    CHECK(r.board.report("done", {}).verified.empty());
    CHECK(r.board.report("done", {}).unknown ==
          std::vector<std::string>{"make test (exit 0), before the last change: src/a.cpp"});
    r.edit("src/a.cpp");
    r.edit("src/b.cpp");
    r.bash("make test", "exit=2 (3 ms)");
    CHECK(r.board.report("done", {}).failed == std::vector<std::string>{"make test (exit 2)"});
    CHECK(r.board.report("done", {}).verified.empty());
    r.bash("make test", "exit=0 (3 ms)");
    CHECK(r.board.report("done", {}).failed.empty());
    agent::Verdict no;
    no.gaps = {"the docs"};
    r.board.on_judge(no);
    auto report = r.board.report("stopped", {.tokens = 400, .cost_usd = 1.5});
    CHECK(report.tokens == 300);
    CHECK(report.cost.usd == 0.5);
    CHECK(report.changed == std::vector<std::string>{"src/a.cpp, src/b.cpp (+6 −3, 2 files)"});
    CHECK(report.verified == std::vector<std::string>{"make test"});
    CHECK(report.unknown.empty());
    CHECK(report.deferred == std::vector<std::string>{"the docs"});
    agent::Verdict yes;
    yes.met = true;
    r.board.on_judge(yes);
    CHECK(r.board.report("done", {}).deferred.empty());
}

TEST_CASE("app board: a check whose line hides its result is said to be unknown", "[app]") {
    using Rows = std::vector<std::string>;
    Rig r;
    r.board.begin("g", "", {});
    r.edit("src/a.cpp");
    r.bash("make test || true", "exit=0 (3 ms)");
    auto report = r.board.report("done", {});
    CHECK(report.verified.empty());
    CHECK(report.unknown == Rows{"make test (result hidden: || true)"});
    // Somebody ran it again so that it tells.
    r.bash("make test", "exit=0 (3 ms)");
    report = r.board.report("done", {});
    CHECK(report.verified == Rows{"make test"});
    CHECK(report.unknown.empty());
    // A line that hides it proves nothing against that, and is told beside it.
    r.bash("make lint; ls", "exit=0 (3 ms)");
    report = r.board.report("done", {});
    CHECK(report.verified == Rows{"make test"});
    CHECK(report.unknown == Rows{"make lint (result hidden: ; ls)"});
}

TEST_CASE("app board: a red gate that nobody ran again is told, a red test is not", "[app]") {
    using Rows = std::vector<std::string>;
    Rig r;
    r.board.begin("g", "", {});
    r.bash("make lint", "exit=2 (3 ms)");
    r.bash("pytest tests/test_a.py", "exit=1 (3 ms)"); // written first, to fail
    r.bash("pytest tests/test_b.py || true", "exit=0 (3 ms)");
    r.edit("src/a.py");
    r.bash("make test", "exit=0 (3 ms)");
    auto report = r.board.report("done", {});
    CHECK(report.verified == Rows{"make test"});
    CHECK(report.failed.empty());
    CHECK(report.unknown == Rows{"make lint (exit 2), before the last change: src/a.py"});
    // Two whose names are the same where a row cuts them are two all the same.
    const std::string in =
        "make -C services/billing/adapters/internal/payments/providers/european ";
    Rig two;
    two.board.begin("g", "", {});
    two.bash(in + "STRICT=1 lint", "exit=2 (3 ms)");
    two.edit("src/a.py");
    two.bash(in + "STRICT=1 test", "exit=0 (3 ms)");
    report = two.board.report("done", {});
    CHECK(report.verified.size() == 1);
    REQUIRE(report.unknown.size() == 1);
    CHECK(report.unknown[0].contains("(exit 2), before the last change: src/a.py"));
    // Of many the last few, and how many came before them.
    for (int i = 0; i < 7; ++i) {
        r.bash(std::format("make part{}", i), "exit=0 (3 ms)");
    }
    CHECK(r.board.report("done", {}).verified == Rows{"make part2",
                                                      "make part3",
                                                      "make part4",
                                                      "make part5",
                                                      "make part6",
                                                      "and 3 earlier checks"});
}

TEST_CASE("app board: a check whose program is not there has not failed", "[app]") {
    using Rows = std::vector<std::string>;
    Rig r;
    r.board.begin("g", "", {});
    r.bash("python -m pytest -q", "exit=127 (3 ms)");
    auto report = r.board.report("done", {});
    CHECK(report.failed.empty());
    CHECK(report.unknown ==
          Rows{"python -m pytest -q did not run (exit 127)"}); // it is all there is
    r.bash("python3 -m pytest -q", "exit=0 (3 ms)");
    report = r.board.report("done", {});
    CHECK(report.verified == Rows{"python3 -m pytest -q"});
    CHECK(report.failed.empty());
    CHECK(report.unknown.empty());
}

TEST_CASE("app board: only a green run of all of it answers for a suite", "[app]") {
    using Rows = std::vector<std::string>;
    const auto [first, again, answered] =
        GENERATE(std::tuple{"pytest -x || true", "pytest -q", true},
                 std::tuple{"go test ./... || true", "go test -count=1 ./...", true},
                 std::tuple{"go test ./... || true", "go test -run=TestFee ./...", false},
                 std::tuple{"pytest || true", "pytest --lf", false},
                 std::tuple{"pytest || true", "pytest tests/test_a.py", false});
    CAPTURE(first, again);
    Rig r;
    r.board.begin("g", "", {});
    r.bash(first, "exit=0 (3 ms)");
    r.bash(again, "exit=0 (3 ms)");
    const auto report = r.board.report("done", {});
    CHECK(report.verified == Rows{again});
    CHECK(report.unknown.empty() == answered);
}

TEST_CASE("app board: a key in a report is masked before a narrow screen can break it", "[app]") {
    const std::string key =
        std::string("sk") +
        "-0123456789abcdefghijklmnopqrstuvwxyz"; // in two pieces: no key-shaped literal in the tree
    const auto mask = [&key](std::string_view text) {
        std::string out{text};
        if (const auto at = out.find(key); at != std::string::npos) {
            out.replace(at, key.size(), "«redacted»");
        }
        return out;
    };
    const auto shown = [](const ui::Report& report) {
        std::string out;
        for (const auto& row : ui::render_report(report, 24, {})) {
            out += row + "\n";
        }
        return out;
    };
    const ui::Report report{.verified = {"KEY=" + key + " make test"},
                            .failed = {"KEY=" + key + " make lint (exit 2)"},
                            .timings = {"KEY=" + key + " make bench 34 s → 0.2 s"},
                            .unknown = {"KEY=" + key + " make e2e (result hidden: x)"}};
    CHECK(mask(shown(report)).contains("sk-0123")); // too late: it is in two rows by now
    CHECK_FALSE(shown(scrubbed(report, mask)).contains("sk-0123"));
}

TEST_CASE("app board: a scratch file is no change, and makes no check older", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.edit("src/a.cpp");
    r.bash("make test && git diff --check", "exit=0 (3 ms)");
    r.write("/tmp/lol-1/scratchpad/7/verify.py");
    r.write("tmp/lol/notes.md");
    r.write("/repo/tmp/lol/notes.md");
    auto report = r.board.report("done", {});
    CHECK(report.verified == std::vector<std::string>{"make test"});
    CHECK(report.changed == std::vector<std::string>{"src/a.cpp (+2 −1, 1 file)"});
    r.files.trees->disk["/other"];
    r.write("../other/a.cpp"); // another checkout, which the check was not of
    CHECK(r.board.report("done", {}).verified == std::vector<std::string>{"make test"});
    r.files.trees->fails = "git is not installed";
    r.bash("make lint", "exit=0 (3 ms)");
    CHECK(r.board.report("done", {}).unknown ==
          std::vector<std::string>{
              "not known whether they still hold, git is not installed:\n  make test (exit 0)\n  "
              "make lint (exit 0)"});
}

TEST_CASE("app board: a call cut off by an Esc is forgotten, another agent's is not", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    provider::ToolCall call;
    call.id = "c1";
    call.name = "bash";
    call.args = {{"command", "make test"}};
    const provider::ToolResult result{.call_id = "c1", .content = "exit=0 (3 ms)"};
    r.board.on_tool("main", call);
    r.board.on_tool("worker:1", call);
    r.board.on_tool("worker:2", call);
    r.board.on_agent("worker:2", "worker", agent::AgentPhase::failed, "m", {});
    r.board.stop();
    r.board.on_tool_result("main", result);
    r.board.on_tool_result("worker:2", result);
    CHECK(r.board.recent().empty());
    r.board.on_tool_result("worker:1", result);
    CHECK(r.board.recent().size() == 1);
}

TEST_CASE("app board: the checklist by PR follows the todo tool's rule, needs and all", "[app]") {
    Rig r;
    r.board.begin("g", "feature", {});
    r.todo(R"([{"text":"schema","status":"in_progress","pr":"db"},)"
           R"({"text":"page","status":"pending","pr":"ui","needs":["db"]},)"
           R"({"text":"csv","status":"pending","pr":"ui"}])");
    CHECK(r.board.take_checklist_news()); // the list is made
    CHECK_FALSE(r.board.take_checklist_news());
    auto groups = r.board.checklist();
    REQUIRE(groups.size() == 2);
    CHECK(groups[0].title == "db");
    CHECK(groups[1].title == "ui");
    CHECK(groups[1].waits == std::vector<std::string>{"db"});
    CHECK(groups[1].items[0].waits.empty()); // said once, on the PR's line
    // The model forgets one: it stays, dropped, as the tool keeps it.
    r.todo(R"([{"text":"schema","status":"done","pr":"db"},)"
           R"({"text":"page","status":"in_progress","pr":"ui","needs":["db"]}])");
    CHECK(r.board.take_checklist_news()); // a PR is finished
    groups = r.board.checklist();
    REQUIRE(groups.size() == 2);
    CHECK(groups[1].waits.empty());
    REQUIRE(groups[1].items.size() == 2);
    CHECK(groups[1].items[1].text == "csv");
    CHECK(groups[1].items[1].state == ui::CheckState::dropped);
    r.todo(R"([{"text":"schema","status":"done","pr":"db"},)"
           R"({"text":"page","status":"done","pr":"ui","needs":["db"]}])");
    const auto report = r.board.report("done", {});
    CHECK(report.plan == std::vector<std::string>{"2 done, 1 dropped", "✗ csv: no reason given"});
    CHECK(r.board.view({}, std::nullopt).total == 2); // what was dropped does not count
}

TEST_CASE("app board: what was given up is counted beside what is done", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.todo(R"([{"text":"a","status":"done"},{"text":"b","status":"dropped","why":"the cap"},)"
           R"({"text":"c","status":"dropped","why":"the cap"},{"text":"d","status":"pending"}])");
    CHECK(r.board.report("stopped", {}).plan.at(0) == "1 of 2 done, 2 dropped");
    r.todo(R"([{"text":"a","status":"done"},{"text":"b","status":"dropped","why":"the cap"},)"
           R"({"text":"c","status":"dropped","why":"the cap"},{"text":"d","status":"dropped"}])");
    CHECK(r.board.report("stopped", {}).plan ==
          std::vector<std::string>{
              "1 done, 3 dropped", "✗ b: the cap", "✗ c: the cap", "✗ d: no reason given"});
}

TEST_CASE("app board: a list nobody kept up is not taken for how far the run is", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.todo(R"([{"text":"code","status":"in_progress"},{"text":"docs","status":"pending"}])");
    const auto work = [&r](int calls) {
        for (int i = 0; i < calls; ++i) {
            r.bash("ls", "exit=0 (3 ms)");
        }
    };
    work(29); // much work in little time
    CHECK(r.board.view({}, std::nullopt).total == 2);
    r.now += 25min; // it waited for its workers
    CHECK(r.board.view({}, std::nullopt).total == 2);
    CHECK(r.board.pulse_state().todo.size() == 2);
    work(1);
    CHECK(r.board.view({}, std::nullopt).total == 0);
    CHECK(r.board.pulse_state().todo.empty());
    CHECK(r.board.report("stopped", {}).plan ==
          std::vector<std::string>{"0 of 2 done 25m ago, not updated since", "○ code", "○ docs"});
    r.todo(R"([{"text":"code","status":"done"},{"text":"docs","status":"pending"}])");
    CHECK(r.board.view({}, std::nullopt).done == 1);
    CHECK(r.board.report("stopped", {}).plan == std::vector<std::string>{"1 of 2 done", "○ docs"});
}

TEST_CASE("app board: a list that is done whole is no news in the report", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.todo(R"([{"text":"code","status":"done"},{"text":"docs","status":"in_progress"}])");
    CHECK(r.board.report("stopped", {}).plan == std::vector<std::string>{"1 of 2 done", "○ docs"});
    r.todo(R"([{"text":"code","status":"done"},{"text":"docs","status":"done"}])");
    CHECK(r.board.report("done", {}).plan.empty());
}

TEST_CASE("app board: an item's need inside its own PR shows on the item", "[app]") {
    Rig r;
    r.board.begin("g", "feature", {});
    r.todo(R"([{"text":"schema","status":"in_progress","pr":"db"},)"
           R"({"text":"index","status":"pending","pr":"db","needs":["schema"]},)"
           R"({"text":"page","status":"pending","pr":"ui","needs":["db"]}])");
    const auto groups = r.board.checklist();
    REQUIRE(groups.size() == 2);
    CHECK(groups[0].waits.empty()); // its own order, nothing the PR waits for
    CHECK(groups[0].items[1].waits == std::vector<std::string>{"schema"});
    CHECK(groups[1].waits == std::vector<std::string>{"db"});
    CHECK(groups[1].items[0].waits.empty()); // said once, on the PR's line
}

TEST_CASE("app board: a pulse ETA that ran out gives way to the pace, else to ?", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.set_eta(5min);
    r.todo(R"([{"text":"a","status":"in_progress"},{"text":"b","status":"pending"}])");
    r.now += 10min;                                  // past it, and no pulse since
    CHECK_FALSE(r.board.view({}, std::nullopt).eta); // no pace yet: `?`, not `~1m`
    r.todo(R"([{"text":"a","status":"done"},{"text":"b","status":"in_progress"}])");
    // One item took 10 min, one is left: that may be three times as big.
    const auto v = r.board.view({}, std::nullopt);
    CHECK(v.eta.value_or(0s) + v.eta_range.value_or(0s) == 30min);
}

TEST_CASE("app board: a row has no speed before its first reply and no unknown window", "[app]") {
    Rig r;
    r.board.on_agent("worker:x", "worker", agent::AgentPhase::start, "p/unknown", {});
    const auto rows = r.board.rows();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].out_tps == 0);
    CHECK(rows[0].context_window == 0);
}

TEST_CASE("app board: a row's speed is its last reply's output over that reply's stream", "[app]") {
    Rig r;
    constexpr std::string_view kRef = "work.router/openai/gpt-6.2-sol";
    r.board.on_agent("worker:x", "worker", agent::AgentPhase::start, kRef, {});
    CHECK(r.board.rows()[0].context_window == 400'000);
    // Asked, 3 s to the first token, then 168 tokens in 2 s: 84 t/s, the wait not counted.
    r.now += 3s;
    r.board.on_text("worker:x", "Looking");
    r.now += 2s;
    r.board.on_text("worker:x", " at it");
    r.board.on_usage("worker:x", kRef, provider::Usage{.in = 10, .out = 168});
    CHECK(r.board.rows()[0].out_tps == 84.0);
    // A wait and a cut reply asked again: only the new stream counts.
    r.now += 10min;
    r.board.on_restart("worker:x");
    r.now += 1s;
    r.board.on_text("worker:x", "x");
    r.now += 4s;
    r.board.on_usage("worker:x", kRef, provider::Usage{.in = 10, .out = 100});
    CHECK(r.board.rows()[0].out_tps == 25.0);
    // Tool calls only, no text: timed from its tool result (the ask), 50 tokens in 5 s.
    r.tool("worker:x", "bash", R"({"command":"ls"})", "ok");
    r.now += 5s;
    r.board.on_usage("worker:x", kRef, provider::Usage{.in = 10, .out = 50});
    CHECK(r.board.rows()[0].out_tps == 10.0);
}

TEST_CASE("app board: what a reply of calls waited for before it was asked is not its time",
          "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.board.on_usage("main", "m", {.out = 5});
    r.now += 60s; // the judge
    r.board.on_judge({.met = false, .gaps = {"no test"}});
    r.now += 2s;
    r.board.on_usage("main", "m", {.out = 100});
    CHECK(r.board.rows(true).at(0).out_tps == 50.0);
}

TEST_CASE("app board: an item left unticked is no open work once the judge said met", "[app]") {
    Rig r;
    r.board.begin("g", "", {});
    r.todo(R"([{"text":"route","status":"done"},{"text":"note","status":"in_progress"}])");
    CHECK(r.board.report("stopped", {}).plan == std::vector<std::string>{"1 of 2 done", "○ note"});
    agent::Verdict met;
    met.met = true;
    r.board.on_judge(met);
    CHECK(r.board.report("done", {}).plan.empty());
    // What was dropped is still said.
    r.todo(R"([{"text":"csv","status":"dropped"},{"text":"note","status":"pending"}])");
    CHECK(r.board.report("done", {}).plan == std::vector<std::string>{"✗ csv: no reason given"});
    r.board.on_judge({}); // sent back
    CHECK(r.board.report("stopped", {}).plan.size() == 3);
}

TEST_CASE("app board: a run taken up again is reported whole", "[app]") {
    Rig r;
    r.facts->begin({},
                   {},
                   {.files = {{.path = "src/a.cpp", .added = 10, .removed = 1},
                              {.path = "docs/b.md", .added = 4}},
                    .checks = {{.command = "make test", .exit = 2}, {.command = "make lint"}}});
    r.board.begin("g",
                  "",
                  {.tokens = 100, .cost_usd = 1.0},
                  {.worked = 90min,
                   .tokens = 5000,
                   .tokens_subs = 4000,
                   .cost_usd = 2.0,
                   .unknown = {"the first part"}});
    r.now += 5min;
    // Before it did anything: what it had is not zero.
    auto report = r.board.report("stopped", {.tokens = 100, .cost_usd = 1.0});
    CHECK(report.elapsed == 95min);
    CHECK(report.tokens == 5000);
    CHECK(report.tokens_subs == 4000);
    CHECK(report.cost.usd == 2.0);
    CHECK_FALSE(report.cost.estimated);
    CHECK(report.unknown ==
          std::vector<std::string>{
              "the first part",
              "not known whether they still hold, the run was stopped after them:\n  make test "
              "(exit 2)\n  make lint (exit 0)"});

    r.edit("src/a.cpp");
    r.edit("src/c.cpp");
    r.bash("make test", "exit=0 (3 ms)");
    report = r.board.report("done", {.tokens = 400, .cost_usd = 1.5, .estimated = true});
    CHECK(report.tokens == 5300);
    CHECK(report.cost.usd == 2.5);
    CHECK(report.cost.estimated);
    CHECK(report.changed ==
          std::vector<std::string>{"src/a.cpp, docs/b.md, src/c.cpp (+18 −3, 3 files)"});
    CHECK(report.verified == std::vector<std::string>{"make test"});
    CHECK(
        report.unknown ==
        std::vector<std::string>{
            "the first part",
            "make lint (exit 0), not known whether it still holds: the run was stopped after it"});
    CHECK(r.board.view({.tokens = 400, .cost_usd = {}}, std::nullopt).tokens == 400); // of this lol

    // The next run has none of it.
    r.facts->begin({});
    r.board.begin("h", "", {.tokens = 400, .cost_usd = 1.5});
    report = r.board.report("done", {.tokens = 410, .cost_usd = 1.75});
    CHECK(report.elapsed == 0s);
    CHECK(report.tokens == 10);
    CHECK(report.cost.usd == 0.25);
    CHECK(report.changed.empty());
    CHECK(report.verified.empty());
    CHECK(report.unknown.empty());
}

TEST_CASE("app board: a run taken up again goes on where its status line was", "[app]") {
    Rig r;
    Ledger ledger(std::nullopt, {}, {});
    // $10 for what this session did before the run, $4 for the run.
    ledger.resume({.tokens = 9000, .cost_usd = 14.0});
    r.board.begin("g",
                  "goal",
                  ledger.totals(),
                  {.worked = 90min, .tokens = 5000, .tokens_subs = 4000, .cost_usd = 4.0});
    r.now += 5min;
    const auto view = [&] { return r.board.whole_view(ledger, std::nullopt); };
    CHECK(view().elapsed == 95min);
    CHECK(view().tokens == 9000);
    CHECK(view().tokens_subs == 4000);
    CHECK(view().cost.usd == 14.0);
    CHECK(r.board.rows(/*main=*/true).at(0).elapsed == 95min); // main's row, right under it
    CHECK(r.board.pulse_state().elapsed == 95min);

    // What is to come is what the whole run cost by what of it is done.
    r.todo(R"([{"text":"a","status":"done"},{"text":"b","status":"in_progress"}])");
    ledger.on_usage({.usage = {.in = 100}, .cost_usd = 1.0});
    CHECK(view().tokens == 9100);
    CHECK(view().cost.usd == 15.0);
    CHECK(view().cost.projected_usd == 20.0); // $10, and twice the $5 of half a run

    // Programs and the pulse's clock have this lol's own.
    const auto own = r.board.view(ledger.totals(), std::nullopt);
    CHECK(own.elapsed == 5min);
    CHECK(own.tokens == 100);
    CHECK(own.tokens_subs == 0);
    CHECK(own.cost.usd == 1.0);
    CHECK(r.board.elapsed() == 5min);

    // The next run has a time of its own, and what the session cost does not fall.
    r.board.begin("h", "", ledger.totals(), {}, /*plain=*/true);
    CHECK(view().elapsed == 0s);
    CHECK(view().tokens == 9100);
    CHECK(view().tokens_subs == 0);
    CHECK(view().cost.usd == 15.0);
}

TEST_CASE("app board: a cost of which a part is unknown is left out, before or after a stop",
          "[app]") {
    Rig r;
    r.board.begin("g", "", {}, {.tokens = 5000}); // no price was known
    auto report = r.board.report("done", {.tokens = 100, .cost_usd = 1.0});
    CHECK(report.tokens == 5100);
    CHECK_FALSE(report.cost.usd);

    r.board.begin("g", "", {}, {.tokens = 5000, .cost_usd = 2.0});
    CHECK(r.board.report("done", {}).cost.usd == 2.0);
    report =
        r.board.report("done", {.tokens = 100, .cost_usd = {}}); // this lol's model has no price
    CHECK(report.tokens == 5100);
    CHECK_FALSE(report.cost.usd);
}
