#include "lol/agent/claims.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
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
