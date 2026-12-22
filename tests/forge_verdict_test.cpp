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
        {"open threads are worked on while the checks still run",
         [](PrFacts& f) {
             f.checks[1].state = CheckState::pending;
             f.unresolved_threads = 2;
         },
         Verdict::threads,
         "2 unresolved review thread(s); 1 check(s) still run"},
        {"a closed PR says how it goes on",
         [](PrFacts& f) { f.state = "CLOSED"; },
         Verdict::unmergeable,
         "gh pr reopen"},
        {"no checks for 20 min names what may start them",
         [](PrFacts& f) {
             f.checks.clear();
             f.head_ref = "feat/x";
             f.head_committed = test_now() - 20min;
         },
         Verdict::stalled,
         "gh workflow run <file> --ref feat/x"},
        {"a check that hangs names where to look",
         [](PrFacts& f) {
             f.checks[1].state = CheckState::pending;
             f.checks[1].started = test_now() - 3h;
         },
         Verdict::stalled,
         "gh run list --commit"},
        {"changes requested, no thread left: who, and how to ask again",
         [](PrFacts& f) {
             f.review_decision = "CHANGES_REQUESTED";
             f.changes_by = {"ann"};
         },
         Verdict::threads,
         "ann requested changes, and no thread is open"},
        {"open threads before being behind: an update restarts every check",
         [](PrFacts& f) {
             f.merge_state = "BEHIND";
             f.unresolved_threads = 1;
         },
         Verdict::threads,
         "1 unresolved"},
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

namespace {

// A job of workflow `workflow` run on `event`, by run and job id, started at `iso`.
Check job(std::string name, CheckState s, std::int64_t run, std::int64_t id, const char* iso) {
    auto c = check(std::move(name), s);
    c.workflow = "ci";
    c.event = "pull_request";
    c.run_id = run;
    c.job_id = id;
    c.app = "github-actions";
    c.started = t(iso);
    return c;
}

} // namespace

TEST_CASE("a run that a newer one replaced no longer decides the verdict",
          "[tools][forge][verdict]") {
    auto f = base();
    // A red run of build, then the same build run again (a push of the same tree, a re-run): green.
    f.checks = {job("build", CheckState::failure, 1, 10, "2026-12-14T10:00:00Z"),
                job("build", CheckState::success, 2, 20, "2026-12-14T10:03:00Z"),
                job("test", CheckState::success, 1, 11, "2026-12-14T10:00:00Z")};
    drop_superseded(f.checks);
    CHECK(f.checks.size() == 2);
    CHECK(decide(f, test_now()).verdict == Verdict::green);

    // Older green, newer red: red.
    f.checks = {job("build", CheckState::success, 1, 10, "2026-12-14T10:00:00Z"),
                job("build", CheckState::failure, 2, 20, "2026-12-14T10:03:00Z")};
    drop_superseded(f.checks);
    REQUIRE(f.checks.size() == 1);
    CHECK(f.checks.front().job_id == 20);
    CHECK(decide(f, test_now()).verdict == Verdict::failing);

    // The same job name on another event or in another workflow is another check: both stay.
    f.checks = {job("build", CheckState::failure, 1, 10, "2026-12-14T10:00:00Z"),
                job("build", CheckState::success, 2, 20, "2026-12-14T10:03:00Z")};
    f.checks[0].event = "push";
    drop_superseded(f.checks);
    CHECK(f.checks.size() == 2);
    CHECK(decide(f, test_now()).verdict == Verdict::failing);
    f.checks = {job("build", CheckState::failure, 1, 10, "2026-12-14T10:00:00Z"),
                job("build", CheckState::success, 2, 20, "2026-12-14T10:03:00Z")};
    f.checks[0].workflow = "nightly";
    drop_superseded(f.checks);
    CHECK(f.checks.size() == 2);
}

TEST_CASE("jobs of one run, or of two workflows, that share a name both decide",
          "[tools][forge][verdict]") {
    auto f = base();
    // Two jobs of the same run named alike (a matrix with an explicit name): they ran side by side,
    // neither is a re-run of the other, and the red one stays red.
    f.checks = {job("build", CheckState::failure, 1, 10, "2026-12-14T10:00:00Z"),
                job("build", CheckState::success, 1, 11, "2026-12-14T10:00:30Z")};
    f.checks[0].completed = t("2026-12-14T10:02:00Z");
    f.checks[1].completed = t("2026-12-14T10:03:00Z");
    drop_superseded(f.checks);
    CHECK(f.checks.size() == 2);
    CHECK(decide(f, test_now()).verdict == Verdict::failing);

    // One after the other in the same run (a matrix with max-parallel: 1, or a re-run): GitHub
    // names no attempt, so which replaced which is unknown, and the red one stays.
    f.checks = {job("build", CheckState::failure, 1, 10, "2026-12-14T10:00:00Z"),
                job("build", CheckState::success, 1, 30, "2026-12-14T10:05:00Z")};
    f.checks[0].completed = t("2026-12-14T10:02:00Z");
    drop_superseded(f.checks);
    CHECK(f.checks.size() == 2);
    CHECK(decide(f, test_now()).verdict == Verdict::failing);

    // Two workflow files with the same display name are two workflows.
    f.checks = {job("build", CheckState::failure, 1, 10, "2026-12-14T10:00:00Z"),
                job("build", CheckState::success, 2, 20, "2026-12-14T10:03:00Z")};
    f.checks[0].workflow_id = 101;
    f.checks[1].workflow_id = 102;
    drop_superseded(f.checks);
    CHECK(f.checks.size() == 2);
    CHECK(decide(f, test_now()).verdict == Verdict::failing);
}

TEST_CASE("the run and workflow of a check are read from the rollup", "[tools][forge][verdict]") {
    const auto c = check_from_json(boost::json::parse(
        R"({"__typename":"CheckRun","name":"build","status":"COMPLETED","conclusion":"SUCCESS",)"
        R"("databaseId":5,"checkSuite":{"app":{"slug":"github-actions"},"workflowRun":)"
        R"({"databaseId":9,"event":"pull_request","workflow":{"name":"ci","databaseId":77}}}})"));
    CHECK(c.workflow == "ci");
    CHECK(c.workflow_id == 77);
    CHECK(c.event == "pull_request");
    CHECK(c.run_id == 9);
}

TEST_CASE("a repository with no CI at all gets no_ci, never green", "[tools][forge][verdict]") {
    auto f = base();
    f.checks.clear();
    f.no_ci = true;
    auto d = decide(f, test_now());
    CHECK(d.verdict == Verdict::no_ci);
    CHECK(to_string(d.verdict) == "no_ci");
    CHECK(d.reason.find("no CI here, so no verdict: the PR stays open; add a workflow and wait for "
                        "green on its head") != std::string::npos);
    // CI is there but reported nothing: never mergeable, whatever GitHub's merge state says.
    for (const char* state : {"CLEAN", "BLOCKED"}) {
        INFO(state);
        f.no_ci = false;
        f.merge_state = state;
        d = decide(f, test_now());
        CHECK(d.verdict != Verdict::green);
        CHECK(d.verdict != Verdict::no_ci);
    }
    // A check that did report is the verdict: no_ci is only for a head with none.
    f = base();
    f.no_ci = true;
    CHECK(decide(f, test_now()).verdict == Verdict::green);
}

TEST_CASE("the verdict advises merging the base in, and logs for red", "[tools][forge][verdict]") {
    auto f = base();
    f.mergeable = "CONFLICTING";
    auto d = decide(f, test_now());
    CHECK(d.reason.find("rebase") == std::string::npos);
    CHECK(d.reason.find("merge the base branch in") != std::string::npos);
    f = base();
    f.merge_state = "BEHIND";
    d = decide(f, test_now());
    CHECK(d.reason.find("rebase") == std::string::npos);
    CHECK(d.reason.find("merge the base branch in") != std::string::npos);
    f = base();
    f.checks[1].state = CheckState::failure;
    d = decide(f, test_now());
    CHECK(d.reason.find("pr {action: \"logs\"}") != std::string::npos);
}
