#include "lol/ui/status.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

// The run from 10-ui § Layout: a /goal mid-build on opus + glm.
RunView sample_run() {
    RunView run;
    run.project = "sales";
    run.goal = "/goal MCP + web search";
    run.models = {"opus", "glm", "glm"};
    run.elapsed = 28min;
    run.eta = 40min;
    run.prs_merged = 1;
    run.prs_planned = 4;
    run.done = 6;
    run.total = 9;
    run.tokens = 2'400'000;
    run.tokens_subs = 860'000;
    run.cost.usd = 3.10;
    run.cost.projected_usd = 7.2;
    run.stages = {{.name = "spec", .state = StageState::done},
                  {.name = "plan", .state = StageState::done},
                  {.name = "merged", .state = StageState::done},
                  {.name = "build", .state = StageState::active, .done = 6, .total = 9},
                  {.name = "ship", .state = StageState::ahead}};
    return run;
}

std::string all_widths(const RunView& run, const Style& style) {
    std::string out;
    for (const std::size_t w : {200UZ, 100UZ, 60UZ, 30UZ}) {
        const auto s = status_line(run, w, style);
        const auto f = flight_map(run, w, style);
        CHECK(text::width(s) <= w);
        CHECK(text::width(f) <= w);
        out += std::format("width {}\n{}\n{}\n", w, test::visible(f), test::visible(s));
    }
    return out;
}

} // namespace

TEST_CASE("ui status: nothing known yet shows ? and no money", "[ui]") {
    RunView run;
    run.goal = "fix the flaky test";
    const auto line = status_line(run, 100, Style{});
    CHECK(line == " fix the flaky test · 0s · ETA ? · 0 tok");
    CHECK(line.find('$') == std::string::npos);   // unpriced: blank, never $0
    CHECK(flight_map(run, 100, Style{}).empty()); // no stages, no flight map
    CHECK(title(run) == "lol · lol");
}

TEST_CASE("ui status: golden rows at 200/100/60/30 columns, plain and coloured", "[ui]") {
    const auto run = sample_run();
    test::check_golden("status_plain", all_widths(run, Style{}));
    test::check_golden("status_color", all_widths(run, Style{.color = true}));
}

TEST_CASE("ui status: subscription, fuel, pause and compaction", "[ui]") {
    auto run = sample_run();
    run.cost = Cost{.subscription = true, .api_usd = 9.0};
    run.fuel = PoolFuel{.ready = 4, .total = 5};
    CHECK(flight_map(run, 200, Style{}).ends_with("2.4M tok · sub ≈ $9 API · pool 4/5 ready"));
    CHECK(status_line(run, 200, Style{}).ends_with("2.4M tok (subs 860k) · sub ≈ $9 API"));

    run.fuel = CreditFuel{41};
    CHECK(flight_map(run, 200, Style{}).ends_with("OR $41 left"));
    run.fuel = PercentFuel{82};
    CHECK(flight_map(run, 200, Style{}).ends_with("82% left"));

    run.fuel = PausedFuel{"14:05"};
    run.state = RunState::paused;
    CHECK(flight_map(run, 200, Style{}).ends_with("⏸ resumes 14:05"));
    CHECK(status_line(run, 200, Style{}).find("⏸ resumes 14:05") != std::string::npos);
    CHECK(title(run) == "⏸ lol · sales · resumes 14:05");

    run.compacting = true;
    CHECK(status_line(run, 200, Style{}).ends_with("ctx ↻"));
}

TEST_CASE("ui status: the terminal title is the short form", "[ui]") {
    auto run = sample_run();
    CHECK(title(run) == "lol · sales · build 66% · ~40m · 3 PRs · ~$3");
    run.prs_merged = 3;
    CHECK(title(run) == "lol · sales · build 66% · ~40m · 1 PR · ~$3");
    run.state = RunState::done;
    CHECK(title(run) == "✓ lol · sales · done");
    run.state = RunState::failed;
    CHECK(title(run) == "✗ lol · sales · failed");
    run.state = RunState::blocked;
    run.blocked_reason = "needs payment";
    CHECK(title(run) == "⏸ lol · sales · needs payment");
}

TEST_CASE("ui status: progress bar", "[ui]") {
    CHECK(bar(0, 0, 4) == "░░░░");
    CHECK(bar(6, 9, 9) == "━━━━━━░░░");
    CHECK(bar(9, 9, 3) == "━━━");
    CHECK(bar(12, 9, 3) == "━━━"); // over-reported progress is clamped
}

TEST_CASE("ui status: pace ETA is ? until an item finishes, then EWMA × items left", "[ui]") {
    PaceEta pace;
    CHECK_FALSE(pace.eta(5).has_value());
    pace.finished(10min);
    CHECK(pace.eta(3) == 30min);
    pace.finished(20min); // 0.3 × 20 + 0.7 × 10 = 13 min
    CHECK(pace.per_item() == 13min);
    CHECK(pace.eta(2) == 26min);
    CHECK(pace.eta(0) == 0s);
    CHECK(pace.eta(-1) == 0s);
}

TEST_CASE("ui status: projected cost waits for 20 % progress, then smooths", "[ui]") {
    CostProjection p;
    p.update(1.0, 0.1);
    CHECK_FALSE(p.projected().has_value());
    p.update(2.0, 0.25); // 8
    REQUIRE(p.projected().has_value());
    CHECK(p.projected().value_or(0) == 8.0);
    p.update(3.0, 0.5); // 6 → 0.3 × 6 + 0.7 × 8 = 7.4
    CHECK(p.projected().value_or(0) > 7.39);
    CHECK(p.projected().value_or(0) < 7.41);
}
