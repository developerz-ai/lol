#include "lol/ui/report.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::ui;
using namespace std::chrono_literals;
using V = std::vector<std::string>;

TEST_CASE("ui report: empty sections are left out", "[ui]") {
    Report r;
    r.elapsed = 3min;
    CHECK(render_report(r, 80, Style{}) == V{"done · 3m · 0 tok"});
}

TEST_CASE("ui report: an answer ends in one line", "[ui]") {
    const Report r{.elapsed = 24s, .tokens = 31'000};
    CHECK(render_report(r, 100, Style{}) == std::vector<std::string>{"done · 24s · 31k tok"});
}

TEST_CASE("ui report: the done report", "[ui]") {
    Report r;
    r.elapsed = 41min;
    r.tokens = 1'200'000;
    r.tokens_subs = 860'000;
    r.cost.usd = 6.10;
    r.decided = {"Page style?: match the docs (default)"};
    r.changed = {"src/tui/status.cpp, src/core/usage.cpp (+312 −40, 9 files)"};
    r.verified = {"cmake --build build && ctest", "lol -p smoke"};
    r.prs = {{.number = 12, .state = "merged"}, {.number = 13, .state = "merged"}};
    r.deferred = {"Windows console colors: no Windows CI runner yet"};
    std::string out = test::joined(render_report(r, 100, Style{}));
    out += test::joined(render_report(r, 45, Style{.color = true}));
    r.outcome = "stopped: Esc";
    r.cost = Cost{};
    r.failed = {"make lint (exit 2)"};
    r.prs = {{.number = 12, .state = "open", .url = "https://github.com/acme/shop/pull/12"}};
    out += test::joined(render_report(r, 100, Style{.color = true}));
    test::check_golden("report", out);
}

TEST_CASE("ui report: it says when lol can be closed, and what that would end", "[ui]") {
    Report r{.elapsed = 41min, .prs = {{.number = 12, .state = "merged"}}};
    const auto head = [&r] { return report_head(r, 100, Style{}); };
    CHECK(head() == "done · 1 PR merged · 41m · 0 tok"); // headless: lol is gone by then
    r.running.emplace();
    CHECK(head() == "done · 1 PR merged · safe to close · 41m · 0 tok");
    r.plain = true; // nobody left the window over a question
    CHECK_FALSE(head().contains("safe"));
    r.plain = false;
    r.outcome = "stopped";
    CHECK_FALSE(head().contains("safe"));
    r.outcome = "done";
    r.running = V{"npm run dev"};
    CHECK(render_report(r, 100, Style{}) == V{"PRs       #12 merged",
                                              "running   npm run dev (ends when you close lol)",
                                              "done · 1 PR merged · 41m · 0 tok"});
    r.running = V{"npm run dev", "make watch"};
    CHECK(render_report(r, 100, Style{}).at(1) ==
          "running   npm run dev · make watch (they end when you close lol)");
}

TEST_CASE("ui report: a narrow head keeps what a reader wants first", "[ui]") {
    Report r;
    r.elapsed = 41min;
    r.tokens = 1'200'000;
    r.tokens_subs = 860'000;
    r.cost.usd = 6.10;
    r.prs = {{.number = 12, .state = "merged"}, {.number = 13, .state = "open"}};
    CHECK(report_head(r, 45, Style{}) == "done · 1 PR merged · 1 open · 41m · $6.10 ·…");
    CHECK(render_report(r, 45, Style{}).back() == report_head(r, 45, Style{}));
    r.prs.back().state = "waits for review"; // as open as any
    CHECK(report_head(r, 45, Style{}).starts_with("done · 1 PR merged · 1 open · "));
}

TEST_CASE("ui report: a PR that waits for a person says where it is", "[ui]") {
    Report r;
    r.prs = {{.number = 12, .state = "merged", .url = "https://github.com/acme/shop/pull/12"},
             {.number = 13, .state = "open", .url = "https://github.com/acme/shop/pull/13"},
             {.number = 7, .state = "merged", .repo = "acme/docs"}};
    CHECK(render_report(r, 100, Style{}).front() ==
          "PRs       #12 merged · #13 open https://github.com/acme/shop/pull/13 · "
          "acme/docs#7 merged");
    CHECK(render_report(r, 60, Style{}) ==
          V{"PRs       #12 merged",
            "          #13 open https://github.com/acme/shop/pull/13",
            "          acme/docs#7 merged",
            "done · 2 PRs merged · 1 open · 0s · 0 tok"});
    r.prs.resize(1); // the only one says so too
    CHECK(render_report(r, 100, Style{}).front() ==
          "PRs       #12 merged https://github.com/acme/shop/pull/12");
    // `gh pr merge` proves no merge: the row says what is known, and where to look.
    r.prs = {
        {.number = 14, .state = "asked to merge", .url = "https://github.com/acme/shop/pull/14"}};
    CHECK(render_report(r, 100, Style{}).front() ==
          "PRs       #14 asked to merge https://github.com/acme/shop/pull/14");
}

TEST_CASE("ui report: items that do not fit one row have one each", "[ui]") {
    Report r;
    r.elapsed = 3min;
    r.plan = {"4 of 6 done",
              "✗ export as CSV: the API has it",
              "✗ a legend: no reason given",
              "○ as PDF"};
    CHECK(render_report(r, 120, Style{}).front() ==
          "plan      4 of 6 done · ✗ export as CSV: the API has it · ✗ a legend: no reason given · "
          "○ as PDF");
    CHECK(render_report(r, 80, Style{}) == V{"plan      4 of 6 done",
                                             "          ✗ export as CSV: the API has it",
                                             "          ✗ a legend: no reason given",
                                             "          ○ as PDF",
                                             "done · 3m · 0 tok"});
    CHECK(render_report(r, 30, Style{}) == V{"plan",
                                             "  4 of 6 done",
                                             "  ✗ export as CSV: the API has",
                                             "    it",
                                             "  ✗ a legend: no reason given",
                                             "  ○ as PDF",
                                             "done · 3m · 0 tok"});
}

TEST_CASE("ui report: what got faster stands between what was checked and what changed", "[ui]") {
    Report r;
    r.verified = {"make test"};
    r.timings = {"python3 report.py 34 s → 0.2 s"};
    r.changed = {"report.py (+7 −2, 1 file)"};
    CHECK(render_report(r, 100, Style{}) == V{"verified  make test",
                                              "measured  python3 report.py 34 s → 0.2 s",
                                              "changed   report.py (+7 −2, 1 file)",
                                              "done · 0s · 0 tok"});
}

TEST_CASE("ui report: what nobody kept of the run has a row of its own", "[ui]") {
    Report r;
    r.deferred = {"the docs"};
    r.unknown = {"what it changed under an older lol", "what it cost before"};
    CHECK(render_report(r, 100, Style{}) ==
          V{"unknown   what it changed under an older lol · what it cost before",
            "deferred  the docs",
            "done · 0s · 0 tok"});
}

TEST_CASE("ui report: what stands under a row of an item stands in from it, broken too", "[ui]") {
    Report r;
    r.unknown = {"nobody knows of these, however long the why is:\n  make test ARGS=1 "
                 "ARGS=2 (exit 0)\n  make lint (exit 2)",
                 "make docs"};
    CHECK(render_report(r, 200, Style{}) ==
          V{"unknown   nobody knows of these, however long the why is:",
            "            make test ARGS=1 ARGS=2 (exit 0)",
            "            make lint (exit 2)",
            "          make docs",
            "done · 0s · 0 tok"});
    CHECK(render_report(r, 34, Style{}) == V{"unknown",
                                             "  nobody knows of these, however",
                                             "  long the why is:",
                                             "    make test ARGS=1 ARGS=2 (exit",
                                             "      0)",
                                             "    make lint (exit 2)",
                                             "  make docs",
                                             "done · 0s · 0 tok"});
}
