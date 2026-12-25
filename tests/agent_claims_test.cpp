#include "lol/agent/claims.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::agent;

TEST_CASE("claims: a result that counts no failures says that the command passed", "[agent]") {
    const auto claimed = [](std::string_view result) {
        return !unbacked_claims(std::format("Ran: make test → {}", result), "worker:a", {}).empty();
    };
    for (const std::string_view passed : {"100% tests passed, 0 tests failed out of 42",
                                          "Tests run: 42, Failures: 0, Errors: 0, Skipped: 1",
                                          "12 passed, 0 failed",
                                          "10 passed, no failures",
                                          "0 errors",
                                          "ok"}) {
        INFO(passed);
        CHECK(claimed(passed));
    }
    for (const std::string_view failed : {"98% tests passed, 1 tests failed out of 42",
                                          "Tests run: 42, Failures: 1, Errors: 0",
                                          "0 passed, 10 failed",
                                          "0 errors, 2 failures",
                                          "exit 0 at first, then it failed",
                                          "failed in 0.12s",
                                          "error[E0382]: use of moved value"}) {
        INFO(failed);
        CHECK_FALSE(claimed(failed));
    }
}

TEST_CASE("claims: a status line is read however it is laid out", "[agent]") {
    // Seen: `Status:     done`, the shape prompts/subagent.md shows, taken for what the report
    // says.
    CHECK(outcome("Findings: x\nStatus:     done\nRan: y") == "done");
    CHECK(outcome("Status: **blocked**: no key") == "blocked");
    CHECK(outcome("Findings: done").empty());
    const auto gist = [](std::string_view status) {
        const auto mail = std::format(
            "finished (nobody else at work):\nagent review:1 · 9 tok · 1s\n{}\nFindings: two",
            status);
        return std::string(report_mail(mail).value_or(ReportMail{}).gist);
    };
    CHECK(gist("Status:     done") == "Findings: two");
    CHECK(gist("Status: done (PR merged)") == "Status: done (PR merged)");
}

namespace {

// A run that added tests and ran them, with the report `says`.
Evidence ran(std::string says) {
    Evidence out;
    out.final_text = std::move(says);
    out.diff_stat = "12\t0\ttests/api.test.js\n40\t3\tsrc/api.js";
    out.change = "--- src/api.js\n  | +const page = 77;\n"
                 "--- tests/api.test.js (new): 14 tests added: pages, sums\n";
    out.commands = {
        {.agent = "main", .command = "npm test", .output = "Tests: 23 passed, 23 total", .seq = 3},
        {.agent = "main",
         .command = "for i in $(seq 12); do npm test; done | sort | uniq -c",
         .output = "      5 OK\n      7 FAIL",
         .seq = 4},
        {.agent = "main",
         .command = "npm run lint",
         .exit_code = 1,
         .output = "9 warnings",
         .seq = 5}};
    return out;
}

// What a `met` with this correction comes to: the report as the user gets it, or what is sent back.
std::string comes_to(const Evidence& evidence, Correction one) {
    const auto verdict = checked_corrections(
        Verdict{.met = true, .gaps = {}, .corrections = {std::move(one)}}, evidence);
    CHECK(verdict.met == verdict.gaps.empty());
    return verdict.met ? corrected(evidence.final_text, verdict.corrections)
                       : "sent back: " + verdict.gaps.at(0);
}

} // namespace

TEST_CASE("corrections: a figure or a file name that lol can look up is put right",
          "[agent][judge]") {
    // Seen: a round of main over the first of these.
    CHECK(comes_to(ran("Verified: 12 new API tests, all pass"),
                   {.wrong = "12 new API tests", .right = "14 new API tests"}) ==
          "Verified: 14 new API tests, all pass");
    CHECK(comes_to(ran("npm test, 12 times: half failed before the fix"),
                   {.wrong = "half failed", .right = "7 of 12 runs failed", .call = 4}) ==
          "npm test, 12 times: 7 of 12 runs failed before the fix");
    // Seen: sent back for the word that the judge put behind the second figure.
    CHECK(comes_to(ran("npm test, 12 times: half failed before the fix"),
                   {.wrong = "half failed", .right = "7 failed and 5 passed", .call = 4}) ==
          "npm test, 12 times: 7 failed and 5 passed before the fix");
    CHECK(comes_to(ran("Verified: npm test, 21 passed. In CI: 21 passed."),
                   {.wrong = "21 passed", .right = "23 passed", .call = 3}) ==
          "Verified: npm test, 23 passed. In CI: 23 passed.");
    auto many = ran("Verified: npm test, 1,150 passed");
    many.commands.push_back(
        {.agent = "main", .command = "npm run all", .output = "1,250 passed", .seq = 9});
    CHECK(comes_to(many, {.wrong = "1,150 passed", .right = "1,250 passed", .call = 9}) ==
          "Verified: npm test, 1,250 passed");
    CHECK(comes_to(ran("Changed: src/app.js"),
                   {.wrong = "Changed: src/app.js", .right = "Changed: src/api.js"}) ==
          "Changed: src/api.js");
}

TEST_CASE("corrections: a false claim is no slip of the pen", "[agent][judge]") {
    const std::string says = "Done: 21 passed, exit 0, the same on MySQL. 12 runs, 12 OK. Your "
                             "rows are untouched. 4 warnings. src/app.js. 12";
    const auto evidence = ran(says);
    for (const Correction& one : std::initializer_list<Correction>{
             {.wrong = "the same on MySQL", .right = "the same on SQLite", .call = 3},
             {.wrong = "Your rows are untouched", .right = "Your rows are gone", .call = 3},
             {.wrong = "21 passed", .right = "21 failed", .call = 3},
             {.wrong = "21 passed", .right = "", .call = 3},
             {.wrong = "21 passed", .right = "23 passed and 7 failed", .call = 4},
             {.wrong = "21 passed", .right = "5 passed", .call = 4},    // fewer that pass
             {.wrong = "12 OK", .right = "5 of 12 OK", .call = 4},      // the same, said otherwise
             {.wrong = "exit 0", .right = "exit 7", .call = 4},         // it did not end well
             {.wrong = "4 warnings", .right = "9 warnings", .call = 5}, // nor did this call
             {.wrong = "4 warnings", .right = "8 warnings", .call = 4}, // stands nowhere
             {.wrong = "4 warnings", .right = "77 warnings"},           // only in quoted code
             {.wrong = "src/app.js", .right = "src/web.js", .call = 4}, // not of the change
             {.wrong = "40 passed", .right = "23 passed", .call = 3},   // not in the report
             {.wrong = "12", .right = "14"},                            // which of them?
         }) {
        INFO(one.wrong << " -> " << one.right);
        CHECK(comes_to(evidence, one).starts_with("sent back: the report: it says \""));
    }
    // An answer is what it says: a wrong one is given again.
    auto answer = evidence;
    answer.diff_stat.clear();
    CHECK(
        comes_to(answer, {.wrong = "21 passed", .right = "23 passed", .call = 3}) ==
        "sent back: the report: it says \"21 passed\", and #3 shows \"23 passed\". Put right what "
        "it tells of, or the report");
}

TEST_CASE("corrections: what a report leaves out is not wrong", "[agent][judge]") {
    // Seen: the bytecode that the run's own tests had left, asked for in the list of files.
    const auto evidence = ran("Changed: src/api.js");
    CHECK(comes_to(evidence,
                   {.wrong = "Changed: src/api.js",
                    .right = "Changed: src/api.js, plus generated __pycache__ files"}) ==
          "Changed: src/api.js");
    CHECK(comes_to(ran("Verified: 23 passed"),
                   {.wrong = "23 passed", .right = "23 passed, 2 failed", .call = 3})
              .starts_with("sent back"));
}

TEST_CASE("corrections: only whole words of the report are replaced", "[agent][judge]") {
    const std::vector<Correction> ones{{.wrong = "2 tests", .right = "3 tests"}};
    CHECK(corrected("12 tests, 2 tests, 1.2 tests, 2 testsuites", ones) ==
          "12 tests, 3 tests, 1.2 tests, 2 testsuites");
    CHECK(corrected("nothing", {}) == "nothing");
    const auto parsed = parse_verdict(
        R"({"verdict": "met", "corrections": [{"wrong": " \"12 new\" ", "right": "14 new",
            "call": 7}, {"wrong": "x", "right": "x"}, {"right": "y"}, {"wrong": 3}, "z",
            {"wrong": "8 more", "right": "9 more", "call": "#4"}]})");
    REQUIRE(parsed);
    CHECK(parsed->met);
    CHECK(parsed->corrections ==
          std::vector<Correction>{{.wrong = "12 new", .right = "14 new", .call = 7},
                                  {.wrong = "8 more", .right = "9 more"}});
}
