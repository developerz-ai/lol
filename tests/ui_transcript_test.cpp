// A scripted /feature-style run played through every UI piece onto an emulated terminal: the
// transcript (scrollback + live area) is the layout of docs/idea/10-ui.md, as a golden.

#include "lol/ui/markdown.hpp"
#include "lol/ui/panel.hpp"
#include "lol/ui/pulse.hpp"
#include "lol/ui/report.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/status.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

struct Run {
    test::VtSink sink{30, 100};
    Screen screen{sink, {.size = {.rows = 30, .cols = 100}, .style = Style{}, .sync = true}};
    test::FakeClock clock;
    RunView view;
    std::vector<AgentRow> agents;
    MarkdownStream text{100, Style{}};
    int painted = 0;

    void frame() {
        std::vector<std::string> rows{flight_map(view, 100, Style{}),
                                      status_line(view, 100, Style{})};
        for (auto& r : panel(agents, clock.now, 100, Style{})) {
            rows.push_back(std::move(r));
        }
        screen.set_frame(std::move(rows));
        screen.set_title(title(view));
        screen.set_preview(std::vector<std::string>{std::string{text.pending()}});
    }

    // Advances time in 10 ms steps, ticking the screen like the app's 10 Hz timer would.
    void advance(std::chrono::milliseconds d) {
        for (auto t = 0ms; t < d; t += 10ms) {
            clock.advance(10ms);
            view.elapsed = std::chrono::duration_cast<std::chrono::seconds>(clock.now - start);
            frame();
            const auto r = screen.tick(clock.now);
            REQUIRE(r.has_value());
            painted += *r ? 1 : 0;
        }
    }

    void say(std::string_view delta) {
        const auto lines = text.feed(delta);
        REQUIRE(screen.print(lines));
    }

    void print(std::vector<std::string> lines) { REQUIRE(screen.print(lines)); }

    std::chrono::steady_clock::time_point start = clock.now;
};

} // namespace

TEST_CASE("ui transcript: a scripted run matches the 10-ui layout, at ≤ 10 Hz", "[ui]") {
    Run run;
    REQUIRE(run.screen.open(1));
    run.view =
        RunView{.project = "lol",
                .goal = "/goal MCP + web search",
                .models = {"opus", "glm"},
                .prs_planned = 4,
                .total = 5,
                .stages = {{.name = "plan", .state = StageState::done},
                           {.name = "merged", .state = StageState::done},
                           {.name = "build", .state = StageState::active, .done = 0, .total = 5},
                           {.name = "ship", .state = StageState::ahead}}};
    run.agents = {{.name = "graph-lite", .action = "checking huge page grants"},
                  {.name = "engine", .action = "generating goldens"},
                  {.name = "ci", .action = "sharding ASan"}};
    run.advance(1s);

    // The coordinator streams a result, a decision and a block, in small deltas.
    constexpr std::string_view kText =
        "The CI agent finished: **ASan split into 6 shards**, PR runs ~7 → ~3 min.\n\n"
        "Decision: kept 6 shards (18 of 20 org runners on wide PRs).\n\n";
    for (std::size_t i = 0; i < kText.size(); i += 7) {
        run.say(kText.substr(i, 7));
        run.advance(20ms);
    }
    run.print(
        {tool_line({.ok = true, .name = "edit", .summary = ".claude/commands/fix-ci.md +1 −1"},
                   100,
                   Style{})});
    run.say("Engine agent blocked on `traversal.cpp`; it resumes when that compiles");
    run.advance(500ms);
    CHECK(run.sink.vt().transcript().back().find("sharding ASan") != std::string::npos);

    run.agents[2].state = AgentState::done;
    run.agents[2].action = "done: ASan 6 shards, macOS nightly";
    run.agents[2].finished_at = run.clock.now;
    run.agents[1].state = AgentState::waiting;
    run.agents[1].action = "waiting: build blocked on graph-lite/src/traversal.cpp";
    run.view.done = 3;
    run.view.prs_merged = 1;
    run.view.tokens = 2'400'000;
    run.view.tokens_subs = 900'000;
    run.view.eta = 40min;
    run.view.cost = Cost{.usd = 3.10, .projected_usd = 7.0};
    run.view.stages[2].done = 3;
    for (auto& a : run.agents) {
        a.elapsed = 27min;
        a.tokens = 239'000;
    }
    run.say(".\n\n");
    run.advance(2s);

    // A pulse, then the end of the run: the done report and the bell.
    const auto pulse = parse_pulse("done CI sharded (#12)\nnow engine goldens\nnext mcp, analysis\n"
                                   "ETA ~40 min (±10)\n");
    REQUIRE(pulse.has_value());
    PulseSnapshot snap;
    snap.elapsed = 32min;
    snap.prs = {{.number = 12, .state = "merged", .ci = ""}};
    snap.prs_planned = 4;
    run.print(
        render_pulse(*pulse, snap, {.tokens = 2'400'000, .cost_usd = 3.10}, "21:40", 100, Style{}));
    run.view.state = RunState::done;
    Report report;
    report.elapsed = 41min;
    report.tokens = 2'400'000;
    report.cost.usd = 6.10;
    report.prs = {{.number = 12, .state = "merged"}, {.number = 13, .state = "merged"}};
    report.verified = {"ctest (green)"};
    run.print(render_report(report, 100, Style{}));
    run.advance(200ms);
    REQUIRE(run.screen.bell());

    CHECK(run.sink.vt().title() == "✓ lol · lol · done");
    CHECK(run.sink.vt().bells() == 1);
    const auto seconds = std::chrono::duration<double>(run.clock.now - run.start).count();
    CHECK(run.painted <= static_cast<int>(seconds * 10) + 1);
    CHECK(run.painted > 0); // unchanged frames are not repainted, so fewer than 10 Hz is right
    test::check_golden("transcript", test::joined(run.sink.vt().transcript()));
}
