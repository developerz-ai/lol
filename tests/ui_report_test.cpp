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
    r.changed = {"src/tui/status.cpp, src/core/usage.cpp (+312 −40, 9 files)"};
    r.verified = {"cmake --build build && ctest (green)", "lol -p smoke (exit 0)"};
    r.prs = {{.number = 12, .state = "merged"}, {.number = 13, .state = "merged"}};
    r.decisions = {"pricing page style: match the docs site (default)"};
    r.deferred = {"Windows console colors: no Windows CI runner yet"};
    std::string out = test::joined(render_report(r, 100, Style{}));
    out += test::joined(render_report(r, 50, Style{.color = true}));
    r.outcome = "stopped: Esc";
    r.cost = Cost{.subscription = true, .api_usd = 9.4};
    r.prs = {{.number = 12, .state = "open"}};
    out += test::joined(render_report(r, 100, Style{}));
    test::check_golden("report", out);
}

TEST_CASE("ui report: headless status prints on change or every 30 s", "[ui]") {
    test::FakeClock clock;
    HeadlessStatus h;
    CHECK(h.due("a", clock.now));
    clock.advance(5s);
    CHECK_FALSE(h.due("a", clock.now));
    CHECK(h.due("b", clock.now));
    clock.advance(29s);
    CHECK_FALSE(h.due("b", clock.now));
    clock.advance(1s);
    CHECK(h.due("b", clock.now));
}
