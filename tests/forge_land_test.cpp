// A PR in a run nobody watches: a fix that was never pushed, red head after red head, a review bot
// out of quota that fails its check. What the merge starts on the base branch is in
// forge_wait_test.cpp.

#include "lol/guards/merge_asked.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::test::FakeGhRunner;
using lol::test::gh_fixture;
using lol::test::ToolHarness;
namespace forge = lol::tools::forge;
namespace json = boost::json;

namespace {

bool has(std::string_view text, std::string_view needle) {
    return text.contains(needle);
}

json::object& pr_of(json::value& response) {
    return response.at("data").at("repository").at("pullRequest").as_object();
}

json::array& checks_of(json::value& response) {
    return pr_of(response)
        .at("commits")
        .at("nodes")
        .as_array()
        .back()
        .at("commit")
        .at("statusCheckRollup")
        .at("contexts")
        .at("nodes")
        .as_array();
}

json::value green() {
    auto v = json::parse(gh_fixture("status_green.json"));
    pr_of(v)["headRefName"] = "feat/x";
    return v;
}

// PR #12, which merges when GitHub is asked to.
struct Land {
    FakeGhRunner gh; // declared first: outlives the harness and its io_context
    ToolHarness h;
    std::vector<std::string> commits; // of its branch, only here
    std::vector<std::string> asked;

    Land() {
        h.services.gh = &gh;
        gh.on({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
        gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
        gh.on_json({"pr view 12"}, gh_fixture("pr_view_merged.json"));
        h.services.unpushed = [this](const std::string& branch,
                                     const std::string& head,
                                     const std::filesystem::path& /*cwd*/) {
            asked.push_back(std::format("{} {}", branch, head.substr(0, 7)));
            return told(commits);
        };
    }

    static boost::asio::awaitable<std::vector<std::string>> told(std::vector<std::string> what) {
        co_return what;
    }

    void now(const json::value& status) {
        gh.reset({"api", "graphql", "number=12"},
                 {.exit_code = 0, .out = json::serialize(status), .err = {}});
    }

    std::string status() { return h.call(forge::pr_tool(), {{"pr", 12}}).content; }

    lol::tools::ToolResult merge() {
        return h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    }
};

} // namespace

// ---- a fix that was never pushed ---------------------------------------------------------------

TEST_CASE("pr_write merge holds back a PR whose branch has commits that are only here, once",
          "[tools][forge]") {
    Land f;
    f.now(green());
    f.commits = {"04af8fc fix the fee"};
    // The base moved as well: an update of the branch now would make the push fail.
    f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "3\n", .err = {}});
    const auto held = f.merge();
    INFO(held.content);
    CHECK(held.is_error);
    CHECK(f.asked == std::vector<std::string>{"feat/x a1b2c3d"});
    CHECK(has(held.content,
              "not merged: branch feat/x here has 1 commit(s) the PR's head a1b2c3d4e lacks:\n"
              "- 04af8fc fix the fee\nPush them, wait, merge again"));
    CHECK(has(held.content, "merge again: this is said once"));
    CHECK(f.gh.count("pr merge") == 0);
    CHECK(f.gh.count("pr update-branch") == 0);

    f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
    SECTION("they are not meant for it") {
        const auto merged = f.merge();
        INFO(merged.content);
        CHECK_FALSE(merged.is_error);
        CHECK(f.gh.count("pr merge") == 1);
    }
    SECTION("one more is said again, and a long list is cut") {
        f.commits.clear();
        for (int i = 0; i < 7; ++i) {
            f.commits.push_back(std::format("04af8f{} step {}", i, i));
        }
        const auto more = f.merge();
        INFO(more.content);
        CHECK(more.is_error);
        CHECK(has(more.content, "has 7 commit(s)"));
        CHECK(has(more.content, "step 4\n- … and 2 more\n"));
        CHECK(f.gh.count("pr merge") == 0);
    }
}

TEST_CASE("pr_write merge goes on when nothing says for sure that a commit stayed here",
          "[tools][forge]") {
    Land f;
    auto status = green();
    SECTION("nothing did, or git cannot tell") {
    }
    SECTION("the PR is a fork's, and its branch has the name of one here") {
        f.commits = {"04af8fc something else"};
        pr_of(status)["isCrossRepository"] = true;
    }
    SECTION("nobody asks git") {
        f.h.services.unpushed = nullptr;
    }
    f.now(status);
    const auto merged = f.merge();
    INFO(merged.content);
    CHECK_FALSE(merged.is_error);
    CHECK(f.gh.count("pr merge") == 1);
}

// ---- red, fix, red -----------------------------------------------------------------------------

namespace {

constexpr std::string_view kStop = "heads of this PR failed in a row: stop pushing guesses";

// The head `sha`, where the job `test` failed on a file that the PR changes.
json::value red(std::string_view sha) {
    auto v = json::parse(gh_fixture("status_failing.json"));
    auto& pr = pr_of(v);
    pr["headRefOid"] = sha;
    pr["files"] = json::object{{"nodes", json::array{json::object{{"path", "src/x.cpp"}}}}};
    for (auto& check : checks_of(v)) {
        if (check.at("name").as_string() == "lint") {
            check.as_object()["status"] = "COMPLETED";
            check.as_object()["conclusion"] = "SUCCESS";
        }
    }
    return v;
}

struct Reds : Land {
    Reds() {
        gh.on({"actions/jobs/102/logs"},
              {.exit_code = 0, .out = gh_fixture("job_log.txt"), .err = {}});
        gh.on({"run", "rerun"}, {.exit_code = 0, .out = "", .err = {}});
    }

    std::string at(const json::value& status) {
        now(status);
        return this->status();
    }
};

} // namespace

TEST_CASE("the third head in a row that fails says to stop guessing", "[tools][forge]") {
    Reds f;
    CHECK_FALSE(has(f.at(red("aaa1")), kStop));
    CHECK_FALSE(has(f.at(red("aaa2")), kStop));
    CHECK_FALSE(has(f.status(), kStop)); // the same head once more
    const auto third = f.at(red("aaa3"));
    CAPTURE(third);
    CHECK(has(third, "verdict: failing"));
    CHECK(has(third, "\n3 heads of this PR failed in a row: stop pushing guesses. Reproduce the "));
    CHECK(has(third, "task {model: \"strong\"}"));
    CHECK(has(f.at(red("aaa4")), "\n4 heads of this PR failed in a row"));
}

TEST_CASE("a head that never ran, or was run again, is no failed attempt", "[tools][forge]") {
    Reds f;
    (void)f.at(red("aaa1"));
    (void)f.at(red("aaa2"));
    auto infra = json::parse(gh_fixture("status_infra.json"));
    pr_of(infra)["headRefOid"] = "aaa3";
    CHECK_FALSE(has(f.at(infra), kStop));
    auto flaky = red("aaa4"); // no error line names what this one changes
    pr_of(flaky)["files"] =
        json::object{{"nodes", json::array{json::object{{"path", "src/other.cpp"}}}}};
    for (auto& check : checks_of(flaky)) {
        check.as_object()["checkSuite"] = json::object{{"workflowRun", {{"databaseId", 9009}}}};
        check.as_object()["databaseId"] = check.at("name").as_string() == "test" ? 202 : 201;
    }
    f.gh.on({"actions/jobs/202/logs"},
            {.exit_code = 0, .out = gh_fixture("job_log.txt"), .err = {}});
    const auto again = f.at(flaky);
    CAPTURE(again);
    CHECK(has(again, "re-ran the failed jobs once"));
    CHECK_FALSE(has(again, kStop));
    CHECK(has(f.at(red("aaa5")), "\n3 heads of this PR failed in a row"));
}

TEST_CASE("a head whose CI passed starts the count of failed ones anew", "[tools][forge]") {
    Reds f;
    (void)f.at(red("aaa1"));
    (void)f.at(red("aaa2"));
    auto passed = green();
    pr_of(passed)["headRefOid"] = "aaa3";
    pr_of(passed)["reviewThreads"] =
        json::object{{"nodes", json::array{json::object{{"isResolved", false}}}}};
    SECTION("threads are open, and CI is green all the same") {
        CHECK(has(f.at(passed), "verdict: threads"));
        CHECK_FALSE(has(f.at(red("aaa4")), kStop));
    }
    SECTION("only another app's check is there yet: that is no CI") {
        checks_of(passed) = json::array{json::object{{"__typename", "StatusContext"},
                                                     {"context", "dco"},
                                                     {"state", "SUCCESS"},
                                                     {"createdAt", "2026-12-14T10:01:00Z"}}};
        CHECK(has(f.at(passed), "verdict: threads"));
        CHECK(has(f.at(red("aaa4")), kStop));
    }
}

// ---- a review app out of quota -----------------------------------------------------------------

namespace {

// A failed check that `app` posted itself, with its own words.
json::object app_failure(std::string_view app, std::string_view title, std::int64_t run = 0) {
    return {{"__typename", "CheckRun"},
            {"name", app},
            {"status", "COMPLETED"},
            {"conclusion", "FAILURE"},
            {"title", title},
            {"startedAt", "2026-12-14T10:00:00Z"},
            {"completedAt", "2026-12-14T10:01:00Z"},
            {"databaseId", 300},
            {"checkSuite",
             {{"app", {{"slug", app}}},
              {"workflowRun",
               run == 0 ? json::value() : json::value(json::object{{"databaseId", run}})}}},
            {"steps", {{"totalCount", run == 0 ? 0 : 4}}}};
}

json::value with(json::object check) {
    auto v = green();
    checks_of(v).push_back(std::move(check));
    return v;
}

void reviewed_by(json::value& status, std::string_view app) {
    pr_of(status)["latestReviews"] =
        json::object{{"nodes",
                      json::array{json::object{{"author", {{"__typename", "Bot"}, {"login", app}}},
                                               {"state", "COMMENTED"},
                                               {"commit", {{"oid", "0123456"}}}}}}};
}

void commented_by(json::value& status, std::string_view app, std::string_view body) {
    pr_of(status)["comments"] =
        json::object{{"nodes",
                      json::array{json::object{{"author", {{"__typename", "Bot"}, {"login", app}}},
                                               {"createdAt", "2026-12-14T10:04:00Z"},
                                               {"updatedAt", "2026-12-14T10:04:00Z"},
                                               {"body", body}}}}};
}

} // namespace

TEST_CASE("a review app out of quota is named, and is no red CI", "[tools][forge]") {
    Land f;
    f.now(with(app_failure(
        "revue",
        GENERATE("Review rate limited", "Review limit reached", "Review limit exceeded"))));
    const auto s = f.status();
    CAPTURE(s);
    CHECK(has(s, "verdict: green"));
    CHECK(has(s, "3 checks passed; mergeable. Not counted: revue, which did not look at the"));
    CHECK(has(s, "- revue · failure · "));
    CHECK(has(s, " · not counted: its own quota is used up"));
    CHECK(has(s, "failed jobs: none"));
    CHECK_FALSE(f.merge().is_error);
}

TEST_CASE("only a review app's own quota excuses its check", "[tools][forge]") {
    Land f;
    SECTION("a job of a workflow, whatever it prints") {
        f.now(with(app_failure("github-actions", "Review rate limited", 9001)));
    }
    SECTION("a CI service without credits ran no test") {
        f.now(with(app_failure("circleci-checks", "Build not run: out of credits")));
    }
    SECTION("nor did one that says the same in a comment") {
        auto status = with(app_failure("circleci-checks", "Build not run: out of credits"));
        commented_by(status, "circleci-checks", "Your organization is out of credits.");
        f.now(status);
    }
    SECTION("an app that reviews may build as well") {
        auto status = with(app_failure("revue", "Build not run: out of credits"));
        reviewed_by(status, "revue");
        f.now(status);
    }
    SECTION("a build that names a review's limit is a build") {
        f.now(with(app_failure("ci", "Build failed: dependency review rate limited")));
    }
    SECTION("nor do more words than those of a refusal excuse it") {
        f.now(with(app_failure("revue", "Review rate limited, 2 critical issues so far")));
    }
    SECTION("a preview is no review") {
        f.now(with(app_failure("hoster", "Deploy Preview: build quota exceeded")));
    }
    SECTION("nor is it one word later") {
        f.now(with(app_failure("hoster", "Deploy Preview rate limited")));
    }
    SECTION("a review app, one that a PR is deployed to, is no reviewer") {
        f.now(with(app_failure("hoster", "Review app not deployed: quota exceeded")));
    }
    SECTION("a review app that found something") {
        auto status = with(app_failure("revue", "2 critical issues: rate limit missing"));
        reviewed_by(status, "revue");
        f.now(status);
    }
    SECTION("a refusal for another reason is a rule of the repository's") {
        f.now(with(app_failure("revue", "Review skipped: the description is empty")));
    }
    const auto s = f.status();
    CAPTURE(s);
    CHECK(has(s, "verdict: failing"));
    CHECK_FALSE(has(s, "not counted"));
    CHECK(f.merge().is_error);
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE("a required check out of quota holds the merge, and the status says why",
          "[tools][forge]") {
    Land f;
    auto status = with(app_failure("revue", "Review rate limited"));
    pr_of(status)["mergeStateStatus"] = "BLOCKED";
    f.now(status);
    f.gh.on_json({"rules/branches/main"},
                 R"([{"type":"required_status_checks","parameters":)"
                 R"({"required_status_checks":[{"context":"revue"}]}}])");
    f.gh.on_json({"api", "repos/{owner}/{repo}/branches/main"}, R"({"name":"main"})");
    const auto s = f.status();
    CAPTURE(s);
    CHECK(has(s, "verdict: stalled"));
    CHECK(
        has(s, "revue is a required check of main, and it did not look at the change: \"Review "));
    CHECK_FALSE(has(s, "not reported on this head"));
    const auto merged = f.merge();
    CHECK(merged.is_error);
    CHECK(has(merged.content, "revue is a required check of main"));
    CHECK(f.gh.count("pr merge") == 0); // nor as an admin
}

TEST_CASE("a check out of quota is no CI when it is alone", "[tools][forge]") {
    Land f;
    auto status = green();
    checks_of(status) = json::array{app_failure("revue", "Review limit reached")};
    f.now(status);
    CHECK(has(f.status(), "verdict: pending"));
    f.gh.state().now = [] { return lol::test::must(forge::parse_time("2026-12-14T10:25:00Z")); };
    CHECK(has(f.status(), "verdict: stalled"));
}

// ---- past what the user let pass ---------------------------------------------------------------

namespace {

// What the session answers when the user typed `line`.
auto heard(std::string line) {
    return [line = std::move(line)](std::int64_t pr, const std::filesystem::path&) {
        lol::guards::MergesAsked user;
        user.typed(line);
        return user.of(pr);
    };
}

json::value failing() {
    auto v = json::parse(gh_fixture("status_failing.json"));
    pr_of(v)["reviewThreads"] = {{"nodes", json::array{{{"isResolved", true}}}}};
    return v;
}

} // namespace

TEST_CASE("pr_write merge goes past a red check on the user's own word alone", "[tools][forge]") {
    Land f;
    f.now(failing());
    f.h.services.merge_asked = heard("fix the average and merge it");
    const auto refused = f.merge();
    INFO(refused.content);
    CHECK(refused.is_error);
    CHECK(has(refused.content, "not merged: PR #12 is not green\n"));
    CHECK(has(refused.content, "nothing else in it: `merge #12 although it is red`"));
    CHECK(f.gh.count("pr merge") == 0);

    f.h.services.merge_asked = heard("merge #13 although it is red");
    CHECK(f.merge().is_error);
    CHECK(f.gh.count("pr merge") == 0);

    // The line it names, as typed.
    f.h.services.merge_asked = heard("merge #12 although it is red");
    const auto merged = f.merge();
    INFO(merged.content);
    CHECK_FALSE(merged.is_error);
    CHECK(f.gh.count("pr merge 12 --squash --match-head-commit "
                     "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678") == 1);
    CHECK(f.gh.count("--admin") == 0);
    CHECK(f.gh.count("pr update-branch") == 0);
    CHECK(has(merged.content, "PR #12 merged (past: 1 failed: test; 1 running: lint): merge sha "));
    CHECK(has(merged.content, "the user let that pass (\"merge #12 although it is red\")"));
}

TEST_CASE("pr_write merge goes past no more than the user named", "[tools][forge]") {
    Land f;
    auto both = json::parse(gh_fixture("status_failing.json")); // a thread is open as well
    f.now(both);
    f.h.services.merge_asked = heard("merge #12 although it is red");
    const auto refused = f.merge();
    INFO(refused.content);
    CHECK(refused.is_error);
    CHECK(has(refused.content, "is not all: 1 unresolved review thread(s)"));
    CHECK(has(refused.content, "`merge #12 although it is red and its review is open`"));
    CHECK(f.gh.count("pr merge") == 0);

    auto open = green();
    pr_of(open)["reviewThreads"] = {{"nodes", json::array{{{"isResolved", false}}}}};
    f.now(open);
    const auto thread = f.merge();
    CHECK(thread.is_error);
    f.h.services.merge_asked = {};
    CHECK(has(f.merge().content, "`merge #12 although its review is open`"));
    f.h.services.merge_asked = heard("merge #12 although its review is open");
    const auto merged = f.merge();
    INFO(merged.content);
    CHECK_FALSE(merged.is_error);
    CHECK(has(merged.content, "merged (past: 1 unresolved review thread(s)): merge sha "));

    // A conflict or a draft no word gets past.
    for (const auto& [key, value] :
         {std::pair<std::string, json::value>{"mergeable", "CONFLICTING"},
          std::pair<std::string, json::value>{"isDraft", true}}) {
        CAPTURE(key);
        Land g;
        auto status = failing();
        pr_of(status)[key] = value;
        g.now(status);
        g.h.services.merge_asked = heard("merge #12 although it is red");
        const auto r = g.merge();
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(g.gh.count("pr merge") == 0);
    }
}

TEST_CASE("pr_write merge tells all of what the user let pass", "[tools][forge]") {
    Land f;
    auto status =
        json::parse(gh_fixture("status_failing.json")); // a check runs and a thread is open
    pr_of(status)["reviewDecision"] = "CHANGES_REQUESTED";
    pr_of(status)["latestReviews"] = {
        {"nodes", json::array{{{"state", "CHANGES_REQUESTED"}, {"author", {{"login", "bob"}}}}}}};
    f.now(status);
    f.h.services.merge_asked = heard("merge #12 although it is red and its review is open");
    const auto merged = f.merge();
    INFO(merged.content);
    CHECK_FALSE(merged.is_error);
    CHECK(has(merged.content,
              "merged (past: 1 failed: test; 1 unresolved review thread(s); 1 running: lint; bob "
              "requested changes): merge sha "));
    CHECK(has(merged.content, "say all of it in the report"));
}

TEST_CASE("pr_write merge: a review let pass leaves the checks their say on the base's tip",
          "[tools][forge]") {
    Land f;
    auto open = green();
    pr_of(open)["reviewThreads"] = {{"nodes", json::array{{{"isResolved", false}}}}};
    SECTION("that GitHub says nothing about") {
    }
    SECTION("that GitHub holds the PR for") {
        pr_of(open)["mergeStateStatus"] = "BEHIND";
    }
    f.now(open);
    f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "3\n", .err = {}});
    f.gh.on({"pr update-branch"}, {.exit_code = 0, .out = "", .err = {}});
    CHECK(has(f.merge().content, "`merge #12 although its review is open`")); // not "it is red"
    for (const std::string_view line :
         {"merge #12 although its review is open",
          "merge #12 although it is red and its review is open"}) { // and nothing is red
        CAPTURE(line);
        f.h.services.merge_asked = heard(std::string{line});
        const auto updated = f.merge();
        INFO(updated.content);
        CHECK(updated.is_error);
        CHECK(has(updated.content, "main has 3 commit(s) that head a1b2c3d4e lacks"));
        CHECK(has(updated.content, "Updated the branch to include them"));
    }
    CHECK(f.gh.count("pr update-branch") == 2);
    CHECK(f.gh.count("pr merge") == 0);
    f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
    const auto merged = f.merge();
    INFO(merged.content);
    CHECK_FALSE(merged.is_error);
    CHECK(has(merged.content, "merged (past: 1 unresolved review thread(s)): merge sha "));
}

TEST_CASE("pr_write merge: what still runs is not red, and is waited for", "[tools][forge]") {
    Land f;
    auto status = green();
    checks_of(status).front().as_object()["status"] = "IN_PROGRESS";
    checks_of(status).front().as_object()["conclusion"] = nullptr;
    f.now(status);
    f.h.services.merge_asked = heard("merge #12 although it is red");
    const auto refused = f.merge();
    INFO(refused.content);
    CHECK(refused.is_error);
    CHECK_FALSE(has(refused.content, "in it: `merge #12"));
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE("pr_write merge past a required check takes an admin", "[tools][forge]") {
    for (const bool admin : {false, true}) {
        CAPTURE(admin);
        Land f;
        auto status = failing();
        pr_of(status)["mergeStateStatus"] = "BLOCKED";
        f.now(status);
        f.gh.reset(
            {"pr merge 12"},
            {.exit_code = 1,
             .out = "",
             .err = "GraphQL: Required status check \"test\" is failing. (mergePullRequest)"});
        f.gh.reset({"pr view 12"}, {.exit_code = 0, .out = R"({"state":"OPEN"})", .err = {}});
        f.gh.on_json(
            {"viewerPermission"},
            std::format(R"({{"data":{{"repository":{{"nameWithOwner":"o/r","defaultBranchRef":)"
                        R"({{"name":"main"}},"viewerPermission":"{}"}}}}}})",
                        admin ? "ADMIN" : "WRITE"));
        f.h.services.merge_asked = heard("merge #12 although it is red");
        const auto r = f.merge();
        INFO(r.content);
        CHECK(f.gh.count("--admin") == (admin ? 1 : 0));
        if (!admin) {
            CHECK(has(r.content, "blocked: needs admin: GitHub still holds "));
            CHECK(has(r.content, "against the merge the user asked for"));
        }
    }
}
