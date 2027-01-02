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
    run.goal = "/goal MCP + web search";
    run.models = {"opus", "glm", "glm"};
    run.elapsed = 28min;
    run.eta = 40min;
    run.prs_merged = 1;
    run.prs_opened = 4;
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

// The row over the status line of a run with stages.
std::string flight_map(const RunView& run, std::size_t width, const Style& style) {
    const auto rows = run_rows(run, width, style);
    REQUIRE(rows.size() == 2);
    return rows.front();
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

TEST_CASE("ui status: the live spinner advances without new tokens", "[ui]") {
    constexpr std::chrono::steady_clock::time_point start{};
    for (const auto& run : {RunView{}, sample_run()}) {
        const auto first = run_rows(run, 80, Style{}, start);
        CHECK(first.back().starts_with("⠋"));
        CHECK(run_rows(run, 80, Style{}, start + 99ms) == first);
        CHECK(run_rows(run, 80, Style{}, start + 100ms).back().starts_with("⠙"));
        CHECK(run_rows(run, 80, Style{}, start + 1s) == first);
        CHECK_FALSE(run_rows(run, 80, Style{}).back().contains("⠋"));
        for (std::size_t w = 0; w <= 100; ++w) {
            const auto rows = run_rows(run, w, Style{.color = true}, start);
            CHECK(text::width(rows.back()) <= w);
        }
    }
}

TEST_CASE("ui status: the spinner stands still while nothing works", "[ui]") {
    constexpr std::chrono::steady_clock::time_point start{};
    auto parked = sample_run();
    parked.resumes_at = "14:05";
    parked.stalled = true;
    auto down = sample_run();
    down.waits_for = "openrouter since 14:05";
    CHECK(run_rows(down, 100, Style{}, start).back().starts_with("⠋")); // others still work
    down.stalled = true;
    for (const auto& run : {parked, down}) {
        CHECK(run_rows(run, 100, Style{}, start) == run_rows(run, 100, Style{}));
        CHECK(run_rows(run, 100, Style{}, start + 100ms) == run_rows(run, 100, Style{}));
    }
}

TEST_CASE("ui status: one cell of the live rows moves, and nothing else", "[ui]") {
    constexpr std::chrono::steady_clock::time_point start{};
    const auto run = sample_run();
    const auto before = run_rows(run, 100, Style{}, start);
    const auto after = run_rows(run, 100, Style{}, start + 100ms);
    REQUIRE(before.size() == 2);
    REQUIRE(after.size() == 2);
    CHECK(before[0] == after[0]); // the flight map
    const auto cell = std::string_view{"⠋"}.size();
    CHECK(before[1].substr(cell) == after[1].substr(cell));
    CHECK(text::width(before[1].substr(0, cell)) == 1);
}

TEST_CASE("ui status: the effort stands after the models, when there is one", "[ui]") {
    RunView run;
    run.models = {"gpt-6.3-astra"};
    const auto without = status_line(run, 100, Style{});
    CHECK_FALSE(without.contains('('));
    run.effort = "high";
    CHECK(status_line(run, 100, Style{}) == " gpt-6.3-astra (high) · 0s · ETA ? · 0 tok");
    CHECK(idle_line(run, 100, Style{}) == " gpt-6.3-astra (high) · 0 tok");
    run.models = {"gpt-6.3-astra", "glm", "glm"};
    CHECK(idle_line(run, 100, Style{}) == " gpt-6.3-astra + glm (high) · 0 tok");
    run.models.clear(); // no model, nothing it is the effort of
    CHECK(idle_line(run, 100, Style{}) == " 0 tok");
    auto mapped = sample_run();
    mapped.effort = "high";
    CHECK_FALSE(flight_map(mapped, 200, Style{}).contains("high"));
    CHECK_FALSE(paused_line("g", 200, Style{}).contains("high"));
    for (std::size_t w = 0; w <= 120; ++w) {
        CHECK(text::width(status_line(mapped, w, Style{.color = true})) <= w);
        CHECK(text::width(idle_line(mapped, w, Style{.color = true})) <= w);
    }
}

TEST_CASE("ui status: nothing known yet shows ? and no money", "[ui]") {
    RunView run;
    run.goal = "fix the flaky test";
    const auto line = status_line(run, 100, Style{});
    CHECK(line == " fix the flaky test · 0s · ETA ? · 0 tok");
    CHECK(line.find('$') == std::string::npos);     // unpriced: blank, never $0
    CHECK(run_rows(run, 100, Style{}).size() == 1); // no stages, no flight map
}

TEST_CASE("ui status: a plain line has no ETA, not even an unknown one", "[ui]") {
    const RunView line{.goal = "what is here?", .plain = true, .tokens = 12'000};
    CHECK_FALSE(status_line(line, 200, Style{}).contains("ETA"));
    CHECK(status_line(RunView{.goal = "a run"}, 200, Style{}).contains("ETA ?"));
}

TEST_CASE("ui status: golden rows at 200/100/60/30 columns, plain and coloured", "[ui]") {
    const auto run = sample_run();
    test::check_golden("status_plain", all_widths(run, Style{}));
    test::check_golden("status_color", all_widths(run, Style{.color = true}));
}

TEST_CASE("ui status: fuel, parking and compaction", "[ui]") {
    auto run = sample_run();
    run.fuel = "82% left";
    CHECK(flight_map(run, 200, Style{}).ends_with("~$3.10 → ~$7 · 82% left"));
    run.resumes_at = "14:05"; // out of fuel: when it goes on replaces what is left
    CHECK(flight_map(run, 200, Style{}).ends_with("⏸ resumes 14:05"));
    CHECK(status_line(run, 200, Style{}).contains("⏸ resumes 14:05"));
    run.waits_for = "openrouter since 14:05";
    CHECK(status_line(run, 200, Style{}).contains("⏸ waiting for openrouter since 14:05"));
    run.compacting = true;
    CHECK(status_line(run, 200, Style{}).ends_with("ctx ↻"));
}

TEST_CASE("ui status: what waits is bold on every row that says it", "[ui]") {
    // Failure first: only the idle line had it so; a run's rows said it as they say what is left.
    constexpr std::string_view kWaits = "\x1b[1m⏸ waiting for openrouter since 14:05\x1b[22m";
    const Style style{.color = true};
    auto run = sample_run();
    run.fuel = "82% left";
    CHECK_FALSE(flight_map(run, 200, style).contains("\x1b[1m"));
    run.waits_for = "openrouter since 14:05";
    CHECK(flight_map(run, 200, style).ends_with(kWaits));
    CHECK(status_line(run, 200, style).ends_with(kWaits));
    CHECK(idle_line(run, 200, style).ends_with(kWaits));
}

TEST_CASE("ui status: under the flight map the status line repeats nothing", "[ui]") {
    using V = std::vector<std::string>;
    auto run = sample_run();
    CHECK(run_rows(run, 100, Style{}).at(1) ==
          " /goal MCP + web search · opus + glm · 28m · 6/9 done · subs 860k tok · $3.10");
    // What a narrow map has no room for is on the status line.
    CHECK(run_rows(run, 60, Style{}).at(1) ==
          " 28m · ETA ~40m · PRs 1/4 · 6/9 done · subs 860k tok · $3.10");
    run.stages.clear();
    CHECK(run_rows(run, 100, Style{}) == V{status_line(run, 100, Style{})});
    test::check_golden("run_rows", [&] {
        std::string out;
        for (const std::size_t w : {200UZ, 100UZ, 60UZ, 30UZ}) {
            out += std::format("width {}\n{}", w, test::joined(run_rows(sample_run(), w, Style{})));
        }
        return out;
    }());
}

TEST_CASE("ui status: a wide estimate is a range, a counted cost is approximate", "[ui]") {
    auto run = sample_run();
    run.eta_range = 25min;
    run.cost.estimated = true;
    CHECK(status_line(run, 200, Style{}).contains("ETA 15m–1h05m"));
    CHECK(status_line(run, 200, Style{}).contains("~$3.10"));
    CHECK(flight_map(run, 200, Style{}).contains("ETA 15m–1h05m"));
    CHECK(idle_line(run, 200, Style{}).ends_with("~$3.10"));
}

TEST_CASE("ui status: an idle REPL still shows the model, the session's tokens and cost", "[ui]") {
    RunView idle;
    idle.models = {"opus"};
    CHECK(idle_line(idle, 100, Style{}) == " opus · 0 tok"); // unpriced: no money, never $0
    idle.tokens = 214'000;
    idle.cost.usd = 0.84;
    CHECK(idle_line(idle, 100, Style{}) == " opus · 214k tok · $0.84");
    // Narrow: the cost goes before the model, the tokens stay.
    CHECK(idle_line(idle, 18, Style{}) == " opus · 214k tok");
    CHECK(idle_line(idle, 10, Style{}) == " 214k tok");
    idle.waits_for = "openrouter since 14:05";
    CHECK(idle_line(idle, 200, Style{}).ends_with("⏸ waiting for openrouter since 14:05"));
    idle.models = {std::string(300, 'm')};
    for (const std::size_t w : {80UZ, 30UZ, 5UZ, 0UZ}) {
        CHECK(text::width(idle_line(idle, w, Style{.color = true})) <= w);
    }
}

TEST_CASE("ui status: the paused line keeps its hint and cuts the goal", "[ui]") {
    CHECK(paused_line("fix it", 100, Style{}) ==
          " ⏸ paused · fix it · your next line continues it, /clear drops it");
    for (const std::size_t w : {80UZ, 60UZ, 30UZ, 5UZ}) {
        CHECK(text::width(paused_line(std::string(200, 'x'), w, Style{.color = true})) <= w);
    }
}

TEST_CASE("ui status: progress bar", "[ui]") {
    CHECK(bar(0, 0, 4) == "░░░░");
    CHECK(bar(6, 9, 9) == "━━━━━━░░░");
    CHECK(bar(9, 9, 3) == "━━━");
    CHECK(bar(12, 9, 3) == "━━━"); // over-reported progress is clamped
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
