#include "lol/tools/forge/verdict.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <vector>

using namespace lol::tools::forge;
using namespace std::chrono_literals;

namespace {

TimePoint t(const char* iso) {
    return lol::test::must(parse_time(iso));
}

Check check(std::string name, CheckState s, int steps = 4) {
    Check c;
    c.name = std::move(name);
    c.state = s;
    c.steps = steps;
    c.started = t("2026-12-14T10:00:00Z");
    if (s != CheckState::pending) {
        c.completed = t("2026-12-14T10:02:00Z");
    }
    return c;
}

PrFacts base() {
    PrFacts f;
    f.number = 7;
    f.state = "OPEN";
    f.head_sha = "abc";
    f.mergeable = "MERGEABLE";
    f.merge_state = "CLEAN";
    f.review_decision = "APPROVED";
    f.head_committed = t("2026-12-14T09:59:00Z");
    f.checks = {check("build", CheckState::success), check("test", CheckState::success)};
    return f;
}

TimePoint test_now() {
    return std::chrono::sys_days(std::chrono::year(2026) / 12 / 14) + 10h + 5min;
}

} // namespace

TEST_CASE("parse_time rejects malformed timestamps", "[tools][forge][verdict]") {
    CHECK_FALSE(parse_time(""));
    CHECK_FALSE(parse_time("2026-12-14"));
    CHECK_FALSE(parse_time("2026-13-14T10:00:00Z"));
    CHECK_FALSE(parse_time("2026-12-14T25:00:00Z"));
    CHECK_FALSE(parse_time("2026-12-xxT10:00:00Z"));
    CHECK(parse_time("2026-12-14T10:00:00.123Z") == parse_time("2026-12-14T10:00:00Z"));
    CHECK(t("2026-12-14T10:00:01Z") - t("2026-12-14T10:00:00Z") == 1s);
}

TEST_CASE("facts_from_json refuses a response without a PR", "[tools][forge][verdict]") {
    CHECK_FALSE(facts_from_json(boost::json::value(nullptr)));
    CHECK_FALSE(facts_from_json(boost::json::parse(R"({"number": 3})")));
}

TEST_CASE("verdict table", "[tools][forge][verdict]") {
    struct Row {
        const char* what;
        void (*edit)(PrFacts&);
        Verdict want;
        const char* reason_has;

        Row(const char* w, void (*e)(PrFacts&), Verdict v, const char* r)
            : what(w), edit(e), want(v), reason_has(r) {}
    };

    const std::vector<Row> rows = {
        {"all passed", [](PrFacts&) {}, Verdict::green, "all 2 checks passed"},
        {"merged", [](PrFacts& f) { f.state = "MERGED"; }, Verdict::green, "already merged"},
        {"closed", [](PrFacts& f) { f.state = "CLOSED"; }, Verdict::unmergeable, "closed"},
        {"billing annotation",
         [](PrFacts& f) {
             f.checks[1].state = CheckState::failure;
             f.checks[1].annotations = {
                 "The job was not started because your account is locked due to a billing issue."};
         },
         Verdict::billing,
         "billing"},
        {"a lint annotation naming a payment file is no billing stop",
         [](PrFacts& f) {
             f.checks[1].state = CheckState::failure;
             f.checks[1].annotations = {"payment.cpp: unused variable 'x'"};
         },
         Verdict::failing,
         "1 failed"},
        {"conflicts",
         [](PrFacts& f) { f.mergeable = "CONFLICTING"; },
         Verdict::unmergeable,
         "conflicts"},
        {"dirty", [](PrFacts& f) { f.merge_state = "DIRTY"; }, Verdict::unmergeable, "conflicts"},
        {"failed with steps",
         [](PrFacts& f) { f.checks[1].state = CheckState::failure; },
         Verdict::failing,
         "1 failed: test"},
        {"failed, none ran",
         [](PrFacts& f) {
             f.checks[0].state = CheckState::failure;
             f.checks[0].steps = 0;
             f.checks[1].state = CheckState::failure;
             f.checks[1].steps = 0;
         },
         Verdict::infra,
         "zero steps"},
        {"one never ran, one real failure",
         [](PrFacts& f) {
             f.checks[0].state = CheckState::failure;
             f.checks[0].steps = 0;
             f.checks[1].state = CheckState::failure;
         },
         Verdict::failing,
         "2 failed"},
        {"status context failure is never infra",
         [](PrFacts& f) {
             f.checks[1].state = CheckState::failure;
             f.checks[1].steps = -1;
         },
         Verdict::failing,
         "failed"},
        {"failure beats pending",
         [](PrFacts& f) {
             f.checks[0].state = CheckState::failure;
             f.checks[1].state = CheckState::pending;
         },
         Verdict::failing,
         "1 failed"},
        {"running",
         [](PrFacts& f) { f.checks[1].state = CheckState::pending; },
         Verdict::pending,
         "1 running: test"},
        {"running for 3 h",
         [](PrFacts& f) {
             f.checks[1].state = CheckState::pending;
             f.checks[1].started = test_now() - 3h;
         },
         Verdict::stalled,
         "more than 2 h"},
        {"old commit first seen now: queued check is not stalled",
         [](PrFacts& f) {
             f.checks[1].state = CheckState::pending;
             f.head_committed = test_now() - 5h;
             f.head_seen = test_now() - 1min;
         },
         Verdict::pending,
         "1 running"},
        {"no checks yet", [](PrFacts& f) { f.checks.clear(); }, Verdict::pending, "register"},
        {"old commit first seen now: no checks yet is not stalled",
         [](PrFacts& f) {
             f.checks.clear();
             f.head_committed = test_now() - 3h;
             f.head_seen = test_now() - 1min;
         },
         Verdict::pending,
         "register"},
        {"no checks 20 min after first seen",
         [](PrFacts& f) {
             f.checks.clear();
             f.head_seen = test_now() - 20min;
         },
         Verdict::stalled,
         "15 min"},
        {"no checks for 20 min",
         [](PrFacts& f) {
             f.checks.clear();
             f.head_committed = test_now() - 20min;
         },
         Verdict::stalled,
         "15 min"},
        {"mergeability unknown",
         [](PrFacts& f) { f.mergeable = "UNKNOWN"; },
         Verdict::pending,
         "computing"},
        {"draft", [](PrFacts& f) { f.draft = true; }, Verdict::unmergeable, "draft"},
        {"behind", [](PrFacts& f) { f.merge_state = "BEHIND"; }, Verdict::unmergeable, "behind"},
        {"open threads",
         [](PrFacts& f) { f.unresolved_threads = 2; },
         Verdict::threads,
         "2 unresolved"},
        {"changes requested",
         [](PrFacts& f) { f.review_decision = "CHANGES_REQUESTED"; },
         Verdict::threads,
         "requested changes"},
        {"threads before blocked",
         [](PrFacts& f) {
             f.merge_state = "BLOCKED";
             f.unresolved_threads = 1;
         },
         Verdict::threads,
         "unresolved"},
        {"a required review is missing: green, and the admin merge's business",
         [](PrFacts& f) { f.review_decision = "REVIEW_REQUIRED"; },
         Verdict::green,
         "GitHub still holds a required review (REVIEW_REQUIRED)"},
        {"a check list that did not page to its end is never green",
         [](PrFacts& f) { f.checks_incomplete = true; },
         Verdict::unmergeable,
         "could not be read in full"},
        {"blocked by rules on a green head: green, named for the admin merge",
         [](PrFacts& f) { f.merge_state = "BLOCKED"; },
         Verdict::green,
         "a branch rule (BLOCKED)"},
        {"a required check that never registered is no rule to merge past: pending",
         [](PrFacts& f) {
             f.merge_state = "BLOCKED";
             f.required_checks = std::vector<std::string>{"build", "deploy"};
         },
         Verdict::pending,
         "required check(s) not reported on this head yet: deploy"},
        {"... and stalled once the head is 15 min old",
         [](PrFacts& f) {
             f.review_decision = "REVIEW_REQUIRED";
             f.required_checks = std::vector<std::string>{"deploy"};
             f.head_committed = t("2026-12-14T09:30:00Z");
         },
         Verdict::stalled,
         "never reported on this head for 15 min: deploy"},
        {"every required check passed: green, the rule named",
         [](PrFacts& f) {
             f.review_decision = "REVIEW_REQUIRED";
             f.required_checks = std::vector<std::string>{"build", "test"};
         },
         Verdict::green,
         "GitHub still holds a required review (REVIEW_REQUIRED)"},
        {"skipped checks still green",
         [](PrFacts& f) { f.checks[1].state = CheckState::skipped; },
         Verdict::green,
         "passed"},
    };
    for (const auto& row : rows) {
        INFO(row.what);
        auto f = base();
        row.edit(f);
        const auto d = decide(f, test_now());
        CHECK(to_string(d.verdict) == to_string(row.want));
        CHECK(d.reason.find(row.reason_has) != std::string::npos);
    }
}

TEST_CASE("facts and render from a recorded status response", "[tools][forge][verdict]") {
    const auto v = boost::json::parse(lol::test::gh_fixture("status_failing.json"));
    const auto* pr = v.at("data").at("repository").as_object().if_contains("pullRequest");
    REQUIRE(pr != nullptr);
    auto f = facts_from_json(*pr);
    REQUIRE(f);
    CHECK(f->number == 12);
    CHECK(f->checks.size() == 3);
    CHECK(f->checks[1].job_id == 102);
    CHECK(f->checks[1].run_id == 9001);
    CHECK(f->checks[1].steps == 6);
    CHECK(f->unresolved_threads == 1);
    const auto d = decide(*f, test_now());
    CHECK(d.verdict == Verdict::failing);
    const auto text = render_status(*f, d);
    CHECK(text.starts_with("verdict: failing — 1 failed: test"));
    CHECK(text.find("✓ build · success · 3m12s") != std::string::npos);
    CHECK(text.find("✗ test · failure") != std::string::npos);
    CHECK(text.find("… lint · in_progress") != std::string::npos);
    CHECK(text.find("failed jobs: test") != std::string::npos);
    CHECK(text.find("mergeable: MERGEABLE (CLEAN)") != std::string::npos);
    CHECK(text.find("review: REVIEW_REQUIRED") != std::string::npos);
    CHECK(text.find("unresolved threads: 1") != std::string::npos);
    CHECK(text.find("https://github.com/acme/widget/pull/12") != std::string::npos);
}

TEST_CASE("a STALE check run never passed: it blocks green, SKIPPED does not",
          "[tools][forge][verdict]") {
    const auto run = [](const char* conclusion) {
        return check_from_json(boost::json::parse(std::string(R"({"__typename":"CheckRun",)") +
                                                  R"("name":"ci","status":"COMPLETED",)" +
                                                  R"("conclusion":")" + conclusion + R"("})"));
    };
    CHECK(run("STALE").state == CheckState::failure);
    CHECK(run("SKIPPED").state == CheckState::skipped);
}
