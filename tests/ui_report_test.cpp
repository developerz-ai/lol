#include "lol/ui/report.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::ui;
using namespace std::chrono_literals;

TEST_CASE("ui report: empty sections are left out", "[ui]") {
    Report r;
    r.elapsed = 3min;
    const auto lines = render_report(r, 80, Style{});
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "done · 3m · 0 tok");
}

TEST_CASE("ui report: the done report", "[ui]") {
    Report r;
    r.elapsed = 41min;
    r.tokens = 1'200'000;
    r.tokens_subs = 860'000;
    r.cost.usd = 6.10;
    r.decided = {"Page style?: match the docs (default)"};
    r.changed = {"src/tui/status.cpp, src/core/usage.cpp (+312 −40, 9 files)"};
    r.verified = {"cmake --build build && ctest (green)", "lol -p smoke (exit 0)"};
    r.prs = {{.number = 12, .state = "merged"}, {.number = 13, .state = "merged"}};
    r.deferred = {"Windows console colors: no Windows CI runner yet"};
    std::string out = test::joined(render_report(r, 100, Style{}));
    out += test::joined(render_report(r, 50, Style{.color = true}));
    r.outcome = "stopped: Esc";
    r.cost = Cost{};
    r.prs = {{.number = 12, .state = "open"}};
    out += test::joined(render_report(r, 100, Style{}));
    test::check_golden("report", out);
}

TEST_CASE("ui report: the plan cuts nothing: what was dropped and what is open", "[ui]") {
    Report r;
    r.elapsed = 3min;
    r.plan = {"4 of 6 done",
              "✗ export as CSV: the API has it",
              "✗ a legend: no reason given",
              "○ as PDF"};
    const auto lines = render_report(r, 120, Style{});
    REQUIRE(lines.size() == 2);
    CHECK(lines[1] == "plan      4 of 6 done · ✗ export as CSV: the API has it · ✗ a legend: no "
                      "reason given · ○ as PDF");
}

TEST_CASE("ui report: what nobody kept of the run has a row of its own", "[ui]") {
    Report r;
    r.deferred = {"the docs"};
    r.unknown = {"what it changed under an older lol", "what it cost before"};
    const auto lines = render_report(r, 100, Style{});
    REQUIRE(lines.size() == 3);
    CHECK(lines[2] == "unknown   what it changed under an older lol · what it cost before");
}
