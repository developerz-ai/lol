#include "lol/agent/judge.hpp"
#include "lol/agent/pr_ledger.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <format>
#include <string>
#include <thread>
#include <vector>

using namespace lol::agent;

TEST_CASE("ledger: upsert merges what each tool saw, and a merge is announced once",
          "[agent][ledger]") {
    PrLedger ledger;
    std::vector<int> merged;
    ledger.set_on_merged([&](const PrEntry& e) { merged.push_back(e.number); });
    ledger.upsert(
        {.number = 7, .base = "main", .state = "open", .gate_cmd = "bin/check", .gate_exit = 0});
    ledger.upsert({.number = 3, .state = "open"});
    ledger.upsert({.number = 7, .head_sha = "abc1234def", .ci = "pending"});
    ledger.upsert({.number = 7, .head_sha = "fff9999aaa", .ci = "green"}); // pushed again
    ledger.upsert({.number = 7, .by = "worker:a"});
    ledger.upsert(
        {.number = 7, .state = "merged", .merged_at = "2026-12-18T10:00:00Z", .by = "main"});
    ledger.upsert({.number = 7, .state = "merged"});
    ledger.upsert({.number = 0, .state = "merged"}); // names no PR
    CHECK(merged == std::vector<int>{7});
    const auto entries = ledger.entries();
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].number == 3);
    const auto& e = entries[1];
    CHECK(e.base == "main");
    CHECK(e.head_sha == "fff9999aaa");
    CHECK(e.gate_cmd == "bin/check");
    CHECK(e.by == "worker:a"); // who opened it, whoever merges it
    const auto merged_here = e.merged_here;
    CHECK((merged_here != std::chrono::steady_clock::time_point{}));
    CHECK(e.review_round == 1);
    CHECK(e.gate_sha == "abc1234def"); // the head it was opened with
    // Pushed since without a new gate: the old pass proves the old head only.
    CHECK(ledger_line(e) == "#7 merged base=main head=fff9999aaa gate=\"bin/check\"→0 (stale: "
                            "ran on abc1234def) ci=green round=1 merged=2026-12-18T10:00:00Z");
    ledger.upsert({.number = 7,
                   .head_sha = "fff9999aaa",
                   .gate_cmd = "bin/check",
                   .gate_exit = 0}); // run again on the new head
    CHECK(ledger_line(ledger.entries()[1]) ==
          "#7 merged base=main head=fff9999aaa gate=\"bin/check\"→0 ci=green round=1 "
          "merged=2026-12-18T10:00:00Z");
    CHECK(ledger.lines().size() == 2);
    CHECK((ledger.entries()[1].merged_here == merged_here)); // of the merge, not of the last look
    // What a later lol reads back is older than all it will run.
    CHECK((pr_entries_from(to_json(ledger.entries()))[1].merged_here ==
           std::chrono::steady_clock::time_point{}));
}

TEST_CASE("ledger: an open PR that waits for a person's review says so", "[agent][ledger]") {
    PrLedger ledger;
    ledger.upsert({.number = 7, .state = "open"});
    ledger.note_review(7, true);
    ledger.note_review(8, true); // not in here, and not taken in
    CHECK(ledger.lines() == std::vector<std::string>{"#7 waits for review"});
    ledger.upsert({.number = 7, .head_sha = "abc1234def", .state = "open"}); // a look at it
    CHECK(ledger_line(ledger.entries()[0]) == "#7 waits for review head=abc1234def");
    ledger.note_review(7, false);
    CHECK(state_shown(ledger.entries()[0]) == "open");
    ledger.note_review(7, true);
    ledger.upsert({.number = 7, .state = "merged"});
    CHECK(state_shown(ledger.entries()[0]) == "merged");
}

TEST_CASE("ledger: it survives run_json, and what does not parse is left out", "[agent][ledger]") {
    PrEntry e{.number = 5,
              .base = "feat/a",
              .head_sha = "abc",
              .state = "open",
              .gate_exit = 2,
              .dependents = {6, 7},
              .by = "worker:a"};
    e.reviews.push_back({.head_sha = "abc", .reviewer_model = "m", .findings = 3, .open = 1});
    const auto json = to_json({e});
    auto back = pr_entries_from(boost::json::parse(boost::json::serialize(json)));
    REQUIRE(back.size() == 1);
    CHECK(back[0] == e);
    CHECK(pr_entries_from(boost::json::parse(R"([{"number": "x"}, 3, {"number": 9}])")).size() ==
          1);
    CHECK(pr_entries_from(boost::json::parse("{}")).empty());
}

TEST_CASE("ledger: a pr status text is read into an entry", "[agent][ledger]") {
    const auto e = pr_entry_of_status(
        "verdict: green — every check passed\npr: #42 (OPEN) https://x/pull/42\nhead: "
        "0123456789abcdef\nchecks:\n  ✓ ci · success\n");
    REQUIRE(e.has_value());
    const auto entry = e.value_or(PrEntry{});
    CHECK(entry.number == 42);
    CHECK(entry.state == "open");
    CHECK(entry.head_sha == "0123456789abcdef");
    CHECK(entry.ci == "green");
    CHECK_FALSE(pr_entry_of_status("no PR for the current branch"));
}

TEST_CASE("ledger: the judge asks about exactly the run's 25 PRs, projected and bounded",
          "[agent][ledger][judge]") {
    std::vector<int> numbers;
    for (int i = 1; i <= 25; ++i) {
        numbers.push_back(100 + i);
    }
    const auto query = pr_query(numbers);
    CHECK(query.contains("p101: pullRequest(number: 101)"));
    CHECK(query.contains("p125: pullRequest(number: 125)"));
    CHECK_FALSE(query.contains("--author"));
    const std::vector<int> many(120, 1);
    const auto big = pr_query(many);
    std::size_t asked = 0;
    for (auto at = big.find("pullRequest("); at != std::string::npos;
         at = big.find("pullRequest(", at + 1)) {
        ++asked;
    }
    CHECK(asked == kPrsPerQuery);

    boost::json::object repo;
    for (int i = 1; i <= 25; ++i) {
        const bool red = i == 25;
        boost::json::array contexts{
            boost::json::object{{"name", "ci"}, {"conclusion", red ? "FAILURE" : "SUCCESS"}},
            boost::json::object{{"context", "lint"}, {"state", "SUCCESS"}}};
        repo[std::format("p{}", 100 + i)] = boost::json::object{
            {"number", 100 + i},
            {"state", i <= 12 ? "MERGED" : "OPEN"},
            {"mergedAt", i <= 12 ? "2026-12-18T00:00:00Z" : ""},
            {"headRefOid", "abcdef0123456789"},
            {"commits",
             boost::json::object{
                 {"nodes",
                  boost::json::array{boost::json::object{
                      {"commit",
                       boost::json::object{
                           {"statusCheckRollup",
                            boost::json::object{
                                {"contexts", boost::json::object{{"nodes", contexts}}}}}}}}}}}}};
    }
    repo["p999"] = nullptr;
    // Still running, and no check at all: neither reads as passing.
    repo["p130"] = boost::json::object{
        {"number", 130},
        {"state", "OPEN"},
        {"headRefOid", "abcdef0123456789"},
        {"commits",
         boost::json::object{
             {"nodes",
              boost::json::array{boost::json::object{
                  {"commit",
                   boost::json::object{
                       {"statusCheckRollup",
                        boost::json::object{
                            {"contexts",
                             boost::json::object{
                                 {"nodes",
                                  boost::json::array{boost::json::object{
                                      {"name", "ci"}, {"conclusion", nullptr}}}}}}}}}}}}}}}};
    // Skipped: nothing ran, so it is no pass either.
    repo["p132"] = boost::json::object{
        {"number", 132},
        {"state", "OPEN"},
        {"headRefOid", "abcdef0123456789"},
        {"commits",
         boost::json::object{
             {"nodes",
              boost::json::array{boost::json::object{
                  {"commit",
                   boost::json::object{
                       {"statusCheckRollup",
                        boost::json::object{
                            {"contexts",
                             boost::json::object{
                                 {"nodes",
                                  boost::json::array{boost::json::object{
                                      {"name", "ci"}, {"conclusion", "SKIPPED"}}}}}}}}}}}}}}}};
    repo["p131"] =
        boost::json::object{{"number", 131}, {"state", "OPEN"}, {"headRefOid", "abcdef0123456789"}};
    const auto answer = boost::json::serialize(
        boost::json::object{{"data", boost::json::object{{"repository", repo}}}});
    const auto lines = pr_state_lines(answer);
    REQUIRE(lines);
    const auto rows = lines.value_or(std::vector<std::string>{});
    REQUIRE(rows.size() == 29);
    CHECK(rows[0] == "999: not found");
    CHECK(rows[1] == "#101 MERGED merged=2026-12-18T00:00:00Z head=abcdef012345 checks: 2 "
                     "passed, 0 skipped, 0 pending, 0 failing");
    CHECK(rows[25] ==
          "#125 OPEN head=abcdef012345 checks: 1 passed, 0 skipped, 0 pending, 1 failing (ci)");
    CHECK(rows[26] ==
          "#130 OPEN head=abcdef012345 checks: 0 passed, 0 skipped, 1 pending, 0 failing");
    CHECK(rows[27] == "#131 OPEN head=abcdef012345 checks: none");
    CHECK(rows[28] ==
          "#132 OPEN head=abcdef012345 checks: 0 passed, 1 skipped, 0 pending, 0 failing");
    CHECK_FALSE(pr_state_lines("not json"));
    CHECK_FALSE(pr_state_lines(R"({"data": {}})"));
}

TEST_CASE("ledger: agents on several threads write and read it at once",
          "[agent][ledger][concurrency]") {
    PrLedger ledger;
    std::atomic<int> merged{0};
    ledger.set_on_merged([&](const PrEntry& e) {
        // Outside the lock: a callback may read the ledger again.
        CHECK(ledger.find(e.number).has_value());
        merged.fetch_add(1);
    });
    constexpr int kThreads = 4;
    constexpr int kPrs = 50;
    {
        std::vector<std::jthread> agents;
        for (int t = 0; t < kThreads; ++t) {
            agents.emplace_back([&ledger, t] {
                for (int n = 1; n <= kPrs; ++n) {
                    ledger.upsert({.number = n,
                                   .head_sha = std::format("{:x}{:07}", t + 10, n),
                                   .state = "open"});
                    ledger.upsert(
                        {.number = n, .reviews = {{.head_sha = std::format("{}", t), .open = t}}});
                    if (t == n % kThreads) {
                        ledger.upsert({.number = n, .state = "merged"});
                    }
                    (void)ledger.lines();
                    (void)ledger.size();
                }
            });
        }
        agents.emplace_back([&ledger] {
            for (int i = 0; i < 200; ++i) {
                for (const auto& e : ledger.entries()) {
                    (void)ledger_line(e);
                }
            }
        });
    }
    CHECK(ledger.size() == kPrs);
    CHECK(merged.load() == kPrs); // each PR announced once, whoever merged it
    for (const auto& e : ledger.entries()) {
        CHECK(e.reviews.size() == kThreads);
    }
}

TEST_CASE("ledger: a CI verdict is of the head it was read on; a new head has none yet",
          "[agent][ledger]") {
    PrLedger ledger;
    ledger.upsert(PrEntry{.number = 7, .head_sha = "aaa1111", .ci = "green"});
    ledger.upsert(PrEntry{.number = 7, .head_sha = "bbb2222"}); // a push after the green run
    CHECK(ledger.entries().front().ci.empty());
    ledger.upsert(PrEntry{.number = 7, .head_sha = "bbb2222", .ci = "pending"});
    ledger.upsert(PrEntry{.number = 7, .state = "open"}); // no head said: the verdict stays
    CHECK(ledger.entries().front().ci == "pending");
    // Its whole name after the short one: the same head, no push and no round of review.
    ledger.upsert(PrEntry{.number = 7, .head_sha = "bbb2222333344445555"});
    CHECK(ledger.entries().front().ci == "pending");
    CHECK(ledger.entries().front().review_round == 1);
}
