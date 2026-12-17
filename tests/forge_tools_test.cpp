#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/ci_logs.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/gh.hpp"
#include "lol/tools/forge/reply.hpp"
#include "lol/tools/forge/review_text.hpp"
#include "lol/tools/forge/threads.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using lol::test::FakeGhRunner;
using lol::test::gh_fixture;
using lol::test::ToolHarness;
namespace forge = lol::tools::forge;

namespace {

bool has(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

// One reviewThreads page as pr_threads' query returns it: threads PRRT_<first>…, the last
// `unresolved` of them unresolved, and a next page when `next_cursor` is non-empty.
std::string thread_page(int first, int n, int unresolved, const std::string& next_cursor) {
    boost::json::array nodes;
    for (int i = 0; i < n; ++i) {
        nodes.push_back(boost::json::object{{"id", std::format("PRRT_{}", first + i)},
                                            {"isResolved", i < n - unresolved},
                                            {"isOutdated", false},
                                            {"path", "src/a.cpp"},
                                            {"line", 1},
                                            {"comments", {{"nodes", boost::json::array{}}}}});
    }
    boost::json::object rt{
        {"pageInfo", {{"hasNextPage", !next_cursor.empty()}, {"endCursor", next_cursor}}},
        {"nodes", std::move(nodes)}};
    return boost::json::serialize(boost::json::object{
        {"data", {{"repository", {{"pullRequest", {{"reviewThreads", std::move(rt)}}}}}}}});
}

// status_green.json with its review threads replaced by these nodes (and more pages behind them).
std::string green_with_threads(boost::json::array nodes, bool more) {
    auto v = boost::json::parse(gh_fixture("status_green.json"));
    v.at("data").at("repository").at("pullRequest").as_object()["reviewThreads"] =
        boost::json::object{{"pageInfo", {{"hasNextPage", more}}}, {"nodes", std::move(nodes)}};
    return boost::json::serialize(v);
}

// status_green.json with one field of the PR replaced.
std::string green_with(std::string_view key, boost::json::value value) {
    auto v = boost::json::parse(gh_fixture("status_green.json"));
    v.at("data").at("repository").at("pullRequest").as_object()[key] = std::move(value);
    return boost::json::serialize(v);
}

// status_green.json with its first 100 threads all resolved and more pages behind them.
std::string green_with_more_threads() {
    boost::json::array nodes;
    for (int i = 0; i < 100; ++i) {
        nodes.push_back(boost::json::object{{"isResolved", true}});
    }
    return green_with_threads(std::move(nodes), true);
}

// status_green.json whose check list continues on a second page.
std::string green_with_more_checks() {
    auto v = boost::json::parse(gh_fixture("status_green.json"));
    auto& contexts = v.at("data")
                         .at("repository")
                         .at("pullRequest")
                         .at("commits")
                         .at("nodes")
                         .as_array()
                         .back()
                         .at("commit")
                         .at("statusCheckRollup")
                         .at("contexts")
                         .as_object();
    contexts["pageInfo"] = boost::json::object{{"hasNextPage", true}, {"endCursor", "ctx1"}};
    return boost::json::serialize(v);
}

// The second page of check contexts for `oid`: one check named `name` concluded `conclusion`.
std::string context_page(std::string_view oid, std::string_view conclusion) {
    const boost::json::object check{{"__typename", "CheckRun"},
                                    {"name", "late-check"},
                                    {"status", "COMPLETED"},
                                    {"conclusion", conclusion},
                                    {"databaseId", 199},
                                    {"checkSuite", {{"workflowRun", {{"databaseId", 9002}}}}},
                                    {"steps", {{"totalCount", 3}}}};
    const boost::json::object rollup{
        {"contexts",
         {{"pageInfo", {{"hasNextPage", false}, {"endCursor", "ctx2"}}},
          {"nodes", boost::json::array{check}}}}};
    return boost::json::serialize(boost::json::object{
        {"data",
         {{"repository",
           {{"pullRequest",
             {{"commits",
               {{"nodes",
                 boost::json::array{boost::json::object{
                     {"commit", {{"oid", oid}, {"statusCheckRollup", rollup}}}}}}}}}}}}}}});
}

constexpr std::string_view kGreenHead = "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678";

struct ForgeHarness {
    FakeGhRunner gh; // declared first: outlives the harness and its io_context
    ToolHarness h;

    ForgeHarness() {
        h.services.gh = &gh;
        // The head contains the base's tip, unless a test says the base moved.
        gh.on({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
    }
};

} // namespace

TEST_CASE("forge tools without gh say how to fix it", "[tools][forge]") {
    ToolHarness h;
    for (const auto* action : {"status", "threads", "logs", "wait"}) {
        const auto r = h.call(forge::pr_tool(), {{"action", action}});
        CHECK(r.is_error);
        CHECK(has(r.content, "gh auth login"));
    }
    for (const auto* action : {"merge", "create", "reply"}) {
        boost::json::object args{{"action", action}, {"title", "t"}, {"body", "b"}};
        args["replies"] = boost::json::array{};
        const auto r = h.call(forge::pr_write_tool(), std::move(args));
        CHECK(r.is_error);
        CHECK(has(r.content, "gh auth login"));
    }
}

TEST_CASE("pr: an unknown action is refused with the valid ones", "[tools][forge]") {
    ForgeHarness f;
    const auto r = f.h.call(forge::pr_tool(), {{"action", "bogus"}});
    CHECK(r.is_error);
    for (const auto* a : {"status", "threads", "logs", "wait"}) {
        CHECK(has(r.content, a));
    }
    CHECK(f.gh.calls.empty());
}

TEST_CASE("pr_write without an action names the actions", "[tools][forge]") {
    ForgeHarness f;
    const auto r = f.h.call(forge::pr_write_tool(), {{"pr", 12}});
    CHECK(r.is_error);
    for (const auto* a : {"create", "reply", "merge"}) {
        CHECK(has(r.content, a));
    }
    CHECK(f.gh.calls.empty());
}

TEST_CASE("pr_write names exactly the argument an action is missing", "[tools][forge]") {
    ForgeHarness f;
    auto r = f.h.call(forge::pr_write_tool(), {{"action", "create"}, {"body", "b"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "pr_write create needs `title`"));
    r = f.h.call(forge::pr_write_tool(), {{"action", "create"}, {"title", "t"}});
    CHECK(has(r.content, "pr_write create needs `body`"));
    r = f.h.call(forge::pr_write_tool(), {{"action", "reply"}});
    CHECK(has(r.content, "pr_write reply needs `replies`"));
    CHECK(f.gh.calls.empty());
}

TEST_CASE("non-JSON output names the command and shows an excerpt", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on({"api", "graphql"},
            {.exit_code = 0, .out = "<html><body>Sign in to GitHub</body></html>", .err = {}});
    const auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "gh api graphql"));
    CHECK(has(r.content, "expected JSON"));
    CHECK(has(r.content, "Sign in to GitHub"));
}

TEST_CASE("pr status: a missing PR is an error, not a verdict", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=999"}, gh_fixture("status_missing.json"), 1);
    const auto r = f.h.call(forge::pr_tool(), {{"pr", 999}});
    CHECK(r.is_error);
    CHECK(has(r.content, "PR #999 not found"));
}

TEST_CASE("pr status is one GraphQL call and renders the block", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_failing.json"));
    const auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    CHECK(f.gh.count("api graphql") == 1);
    CHECK(has(r.content, "verdict: failing"));
    CHECK(has(r.content, "head: a1b2c3d4e5f60718293a4b5c6d7e8f9012345678"));
    CHECK(has(r.content, "failed jobs: test"));
}

TEST_CASE("pr {} is the current branch's status, in the same single call", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "branch={branch}"}, gh_fixture("status_branch.json"));
    const auto r = f.h.call(forge::pr_tool(), {});
    REQUIRE_FALSE(r.is_error);
    CHECK(f.gh.calls.size() == 1);
    CHECK(has(r.content, "verdict: green"));
}

TEST_CASE("pr status: a failed re-run request does not use up the one re-run", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_infra.json"));
    f.gh.on({"run", "rerun", "777", "--failed"}, {.exit_code = 1, .out = "", .err = "HTTP 502"});
    f.gh.on({"run", "rerun", "777", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
    auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(has(r.content, "not counted"));
    r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(has(r.content, "run 777 restarted"));
    r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(has(r.content, "already re-run once"));
    CHECK(f.gh.count("run rerun 777 --failed") == 2);
}

TEST_CASE("pr status re-runs infra failures once per workflow run", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_infra.json"));
    f.gh.on({"run", "rerun", "777", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
    auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(has(r.content, "verdict: infra"));
    CHECK(has(r.content, "re-ran the failed jobs once"));
    CHECK(f.gh.count("run rerun 777 --failed") == 1);
    r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(has(r.content, "already re-run once"));
    CHECK(f.gh.count("run rerun") == 1);
}

TEST_CASE("two concurrent infra checks restart a run once", "[tools][forge][concurrency]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_infra.json"));
    f.gh.on({"run", "rerun", "777", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.hold("run rerun 777", std::chrono::milliseconds(200)); // the first restart stays open
    const auto cwd = f.h.dir.path();
    const auto s = lol::test::run(f.h.io, forge::fetch_status(f.gh, 12, cwd));
    REQUIRE(s);
    std::vector<std::string> notes;
    for (int i = 0; i < 2; ++i) {
        boost::asio::co_spawn(f.h.io,
                              forge::settle_status(f.gh, *s, cwd),
                              [&notes](const std::exception_ptr& e, forge::Settled settled) {
                                  REQUIRE_FALSE(e);
                                  notes.push_back(std::move(settled.text));
                              });
    }
    f.h.io.restart();
    f.h.io.run();
    REQUIRE(notes.size() == 2);
    CHECK(f.gh.count("run rerun 777 --failed") == 1);
    CHECK(((has(notes[0], "restarted") && has(notes[1], "already re-run once")) ||
           (has(notes[1], "restarted") && has(notes[0], "already re-run once"))));
}

TEST_CASE("a failed restart request leaves the run eligible for the next check", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_infra.json"));
    f.gh.on({"run", "rerun", "777", "--failed"}, {.exit_code = 1, .out = "", .err = "HTTP 502"});
    f.gh.on({"run", "rerun", "777", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
    auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(has(r.content, "not counted"));
    r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(has(r.content, "restarted"));
    CHECK(f.gh.count("run rerun 777 --failed") == 2);
}

TEST_CASE("the stall clock starts per PR: a second PR on a seen sha is not stalled at once",
          "[tools][forge]") {
    FakeGhRunner gh;
    auto t = lol::test::must(forge::parse_time("2026-12-14T10:00:00Z"));
    gh.state().now = [&t] { return t; };
    const auto first = gh.state().first_seen(12, "abc");
    t += std::chrono::minutes(20);
    CHECK(gh.state().first_seen(12, "abc") == first); // the same PR keeps its clock
    CHECK(gh.state().first_seen(13, "abc") == t);     // a new PR on the same sha starts now
}

TEST_CASE("a check on the second page of contexts decides the verdict", "[tools][forge]") {
    SECTION("a red check past the first 100 is failing, not green") {
        ForgeHarness f;
        f.gh.on_json({"cursor=ctx1"}, context_page(kGreenHead, "FAILURE"));
        f.gh.on_json({"api", "graphql", "number=12"}, green_with_more_checks());
        const auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
        INFO(r.content);
        CHECK(has(r.content, "verdict: failing"));
        CHECK(has(r.content, "late-check"));
    }
    SECTION("a complete green list past one page is green") {
        ForgeHarness f;
        f.gh.on_json({"cursor=ctx1"}, context_page(kGreenHead, "SUCCESS"));
        f.gh.on_json({"api", "graphql", "number=12"}, green_with_more_checks());
        const auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
        INFO(r.content);
        CHECK(has(r.content, "verdict: green"));
        CHECK(has(r.content, "late-check"));
    }
    SECTION("a head that moves between pages gives no verdict") {
        ForgeHarness f;
        f.gh.on_json({"cursor=ctx1"},
                     context_page("0000000000000000000000000000000000000000", "SUCCESS"));
        f.gh.on_json({"api", "graphql", "number=12"}, green_with_more_checks());
        const auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
        CHECK(r.is_error);
        CHECK(has(r.content, "head moved"));
    }
}

TEST_CASE("pr_write merge refuses a head that is not green", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_failing.json"));
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "not merged"));
    CHECK(has(r.content, "verdict: failing"));
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE("pr status counts unresolved threads past the first 100", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"isOutdated", "cursor=c1"}, thread_page(101, 30, 2, ""));
    f.gh.on_json({"isOutdated"}, thread_page(1, 100, 0, "c1"));
    f.gh.on_json({"api", "graphql", "number=12"}, green_with_more_threads());
    const auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "verdict: threads"));
    CHECK(has(r.content, "unresolved threads: 2"));
    CHECK(f.gh.count("isOutdated") == 2);
}

TEST_CASE("pr_write merge refuses when thread 101+ is unresolved", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"isOutdated", "cursor=c1"}, thread_page(101, 1, 1, ""));
    f.gh.on_json({"isOutdated"}, thread_page(1, 100, 0, "c1"));
    f.gh.on_json({"api", "graphql", "number=12"}, green_with_more_threads());
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "verdict: threads"));
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE("pr_write merge re-checks at merge time: a green that regressed is refused",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_failing.json"));
    REQUIRE(has(f.h.call(forge::pr_tool(), {{"pr", 12}}).content, "verdict: green"));
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "verdict: failing"));
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE(
    "pr_write merge re-checks at merge time: a dismissed approval on the same head is refused",
    "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.on_json({"api", "graphql", "number=12"},
                 green_with("reviewDecision", "CHANGES_REQUESTED"));
    REQUIRE(has(f.h.call(forge::pr_tool(), {{"pr", 12}}).content, "verdict: green"));
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "requested changes"));
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE("pr_write merge of a head lol reviewed is still refused while a thread is unresolved",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json(
        {"api", "graphql", "number=12"},
        green_with_threads(boost::json::array{boost::json::object{{"isResolved", false}}}, false));
    const auto r = f.h.call(forge::pr_write_tool(),
                            {{"action", "merge"}, {"pr", 12}, {"reviewed", kGreenHead}});
    CHECK(r.is_error);
    CHECK(has(r.content, "verdict: threads"));
    CHECK(f.gh.count("pr merge") == 0);
    CHECK(f.gh.count("--admin") == 0);
}

TEST_CASE("pr_write merge refuses a partial status response instead of reading it as green",
          "[tools][forge]") {
    ForgeHarness f;
    auto v = boost::json::parse(green_with("reviewThreads", nullptr));
    v.as_object()["errors"] = boost::json::array{boost::json::object{
        {"message", "Something went wrong"}, {"path", boost::json::array{"repository"}}}};
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v), 1);
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "partial data"));
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE(
    "pr_write merge reports a queued merge as not merged, and an unreadable one as unverified",
    "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr", "view", "12"}, R"({"state":"OPEN","mergeCommit":null,"url":"u"})");
    f.gh.on({"pr", "view", "12"}, {.exit_code = 1, .out = "", .err = "HTTP 502"});
    auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "queued to merge (state OPEN)"));
    CHECK(has(r.content, "not merged yet"));
    CHECK_FALSE(has(r.content, "branch deleted"));
    r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(has(r.content, "could not be read back"));
    CHECK_FALSE(has(r.content, "merge sha"));
}

TEST_CASE("pr_write merge merges exactly the green head sha", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    REQUIRE_FALSE(f.h.call(forge::pr_tool(), {{"pr", 12}}).is_error);
    const auto r =
        f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}, {"method", "rebase"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(f.gh.count("pr merge 12 --rebase --delete-branch --match-head-commit "
                     "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678") == 1);
    CHECK(f.gh.count("--admin") == 0);
    CHECK(has(r.content, "merge sha 0123456789abcdef0123456789abcdef01234567"));
    CHECK(f.gh.count("api graphql") == 2); // pr_status, then pr_merge's own check right before
    CHECK(f.gh.count("compare/main...a1b2c3d4e5f60718293a4b5c6d7e8f9012345678 --jq .behind_by") ==
          1); // built on the base's tip
    CHECK(has(r.content, "branch deleted"));
}

TEST_CASE("pr_write merge updates, and never merges, a green head the base moved past",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "3\n", .err = {}});
    f.gh.on({"pr update-branch 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(f.gh.count("pr merge") == 0);
    CHECK(f.gh.count("pr update-branch 12") == 1);
    CHECK(has(r.content, "main has 3 commit(s) that head a1b2c3d4e lacks"));
    CHECK(has(r.content, "Updated the branch"));
    CHECK(has(r.content, "pr {action: \"wait\"}, then merge again"));
}

TEST_CASE("pr_write merge reports a branch it cannot update, unmerged", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "1\n", .err = {}});
    f.gh.on({"pr update-branch 12"},
            {.exit_code = 1, .out = "", .err = "merge conflict between base and head"});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(f.gh.count("pr merge") == 0);
    CHECK(has(r.content, "updating the branch failed"));
    CHECK(has(r.content, "Merge main into the branch"));
}

TEST_CASE("pr_write merge refuses when it cannot tell whether the base moved", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "null\n", .err = {}});
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(f.gh.count("pr merge") == 0);
    CHECK(has(r.content, "cannot compare with main"));
}

TEST_CASE("pr_write merge leaves a base with a merge queue to the queue", "[tools][forge]") {
    ForgeHarness f;
    auto v = boost::json::parse(gh_fixture("status_green.json"));
    v.at("data").at("repository").at("pullRequest").as_object()["isMergeQueueEnabled"] = true;
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    CHECK(f.gh.count("compare/") == 0);
    CHECK(f.gh.count("pr merge 12") == 1);
}

TEST_CASE("pr_write merge reports the forge's refusal with the current verdict", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_failing.json"));
    f.gh.on({"pr merge"},
            {.exit_code = 1,
             .out = "",
             .err = "head branch was modified. Review and try the merge again."});
    REQUIRE_FALSE(f.h.call(forge::pr_tool(), {{"pr", 12}}).is_error);
    const auto r = f.h.call(forge::pr_write_tool(),
                            {{"action", "merge"}, {"pr", 12}, {"reviewed", kGreenHead}});
    CHECK(r.is_error);
    CHECK(has(r.content, "head branch was modified"));
    CHECK(has(r.content, "verdict: failing"));
    CHECK(f.gh.count("--admin") == 0); // GitHub's own rules still guard the merge itself
}

TEST_CASE("pr threads pages with cursors, dedups by id, hides resolved", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"reviewThreads", "cursor=Y3Vyc29yOjE="}, gh_fixture("threads_page2.json"));
    f.gh.on_json({"reviewThreads"}, gh_fixture("threads_page1.json"));
    const auto r = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    CHECK(f.gh.calls.size() == 2);
    CHECK(has(r.content, "2 unresolved of 3 threads; showing 2"));
    CHECK(has(r.content, "thread PRRT_1 · src/a.cpp:42"));
    CHECK(has(r.content, "thread PRRT_3 · src/b.cpp:0 [outdated]"));
    CHECK_FALSE(has(r.content, "thread PRRT_2"));
    CHECK(has(r.content, "  - reviewer: please fix PRRT_1"));
    CHECK(has(r.content, "  - ghost: +1"));
    CHECK(has(r.content, "+int x = 0;"));
    CHECK_FALSE(has(r.content, " line 4\n")); // the hunk keeps only its last 15 lines

    const auto all = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}, {"all", true}});
    CHECK(has(all.content, "thread PRRT_2 · src/a.cpp:42 [resolved]"));
}

TEST_CASE("pr threads stops on a repeated cursor instead of looping", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"reviewThreads", "cursor="}, gh_fixture("threads_loop.json"));
    f.gh.on_json({"reviewThreads"}, gh_fixture("threads_page1.json"));
    const auto r = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "did not advance"));
    CHECK(f.gh.calls.size() == 2);
}

TEST_CASE("pr threads resolves the current branch's PR when none is given", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"pr", "view", "--json", "number"}, gh_fixture("pr_view_number.json"));
    f.gh.on_json({"reviewThreads", "number=12"}, gh_fixture("threads_page2.json"));
    const auto r = f.h.call(forge::pr_tool(), {{"action", "threads"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "PR #12"));
}

TEST_CASE("reply_document batches every reply into one aliased mutation", "[tools][forge]") {
    const auto doc = forge::reply_document(
        {{.thread_id = "PRRT_1", .body = "fixed in abc", .resolve = true},
         {.thread_id = "PRRT_2", .body = "won't: \"quoted\"", .resolve = false}});
    CHECK(doc.query.starts_with("mutation($t0: ID!, $b0: String!, $t1: ID!, $b1: String!)"));
    CHECK(has(
        doc.query,
        "r0: addPullRequestReviewThreadReply(input: {pullRequestReviewThreadId: $t0, body: $b0})"));
    CHECK(has(doc.query, "r1: addPullRequestReviewThreadReply"));
    CHECK_FALSE(has(doc.query, "resolveReviewThread")); // resolves go only after a reply posted
    CHECK_FALSE(has(doc.query, "quoted"));              // values only as variables
    REQUIRE(doc.variables.size() == 4);
    CHECK(doc.variables[3].second == "won't: \"quoted\"");
}

TEST_CASE("resolve_document resolves only the given replies, aliased by reply index",
          "[tools][forge]") {
    const auto doc = forge::resolve_document({{2, "PRRT_3"}});
    CHECK(doc.query == "mutation($t2: ID!) { s2: resolveReviewThread(input: {threadId: $t2}) { "
                       "thread { isResolved } } }");
    REQUIRE(doc.variables.size() == 1);
    CHECK(doc.variables[0].second == "PRRT_3");
}

TEST_CASE("pr_write reply never resolves a thread whose reply failed", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"addPullRequestReviewThreadReply"},
                 R"({"data":{"r0":null},"errors":[{"path":["r0"],"message":"locked"}]})",
                 1);
    const auto r = f.h.call(
        forge::pr_write_tool(),
        {{"action", "reply"},
         {"replies",
          boost::json::array{boost::json::object{{"thread_id", "PRRT_1"}, {"body", "done"}}}}});
    CHECK(r.is_error);
    CHECK(has(r.content, "PRRT_1: error: locked"));
    CHECK(f.gh.count("resolveReviewThread") == 0);
}

TEST_CASE("pr_write reply reports a resolve that GitHub did not confirm", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"addPullRequestReviewThreadReply"}, R"({"data":{"r0":{"comment":{"url":"u"}}}})");
    f.gh.on_json({"resolveReviewThread"}, R"({"data":{"s0":{"thread":{"isResolved":false}}}})");
    const auto r = f.h.call(
        forge::pr_write_tool(),
        {{"action", "reply"},
         {"replies",
          boost::json::array{boost::json::object{{"thread_id", "PRRT_1"}, {"body", "done"}}}}});
    CHECK(r.is_error);
    CHECK(has(r.content, "PRRT_1: posted; resolve error: not resolved"));
}

TEST_CASE("pr_write reply: a reply with no comment returned is not posted and not resolved",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"addPullRequestReviewThreadReply"},
                 R"({"data":{"r0":{"comment":null},"r1":{"comment":{"url":"u"}}}})");
    f.gh.on_json({"resolveReviewThread"}, R"({"data":{"s1":{"thread":{"isResolved":true}}}})");
    const auto r = f.h.call(
        forge::pr_write_tool(),
        {{"action", "reply"},
         {"replies",
          boost::json::array{boost::json::object{{"thread_id", "PRRT_1"}, {"body", "done"}},
                             boost::json::object{{"thread_id", "PRRT_2"}, {"body", "ok"}}}}});
    CHECK(r.is_error);
    CHECK(has(r.content, "1 of 2 replies posted"));
    CHECK(has(r.content, "PRRT_1: error: reply not posted"));
    CHECK(has(r.content, "PRRT_2: posted + resolved"));
    CHECK(f.gh.count("threadId: $t0") == 0);
}

TEST_CASE("pr_write reply reports per-reply errors from a partial response", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"resolveReviewThread"}, R"({"data":{"s0":{"thread":{"isResolved":true}}}})");
    f.gh.on_json(
        {"api", "graphql", "addPullRequestReviewThreadReply"}, gh_fixture("reply_partial.json"), 1);
    const auto r = f.h.call(
        forge::pr_write_tool(),
        {{"action", "reply"},
         {"replies",
          boost::json::array{
              boost::json::object{{"thread_id", "PRRT_1"}, {"body", "done"}},
              boost::json::object{{"thread_id", "PRRT_bad"}, {"body", "x"}, {"resolve", true}}}}});
    CHECK(r.is_error);
    CHECK(f.gh.calls.size() == 2); // the replies, then the one resolve for the posted reply
    // the failed reply asked to resolve too: only the posted reply's thread is resolved
    CHECK(f.gh.count("threadId: $t0") == 1);
    CHECK(f.gh.count("threadId: $t1") == 0);
    CHECK(has(r.content, "1 of 2 replies posted"));
    CHECK(has(r.content, "PRRT_1: posted + resolved"));
    CHECK(has(r.content, "PRRT_bad: error: Could not resolve"));
}

TEST_CASE("pr_write reply: all posted is a success", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"resolveReviewThread"}, R"({"data":{"s0":{"thread":{"isResolved":true}}}})");
    f.gh.on_json({"api", "graphql"}, gh_fixture("reply_ok.json"));
    const auto r = f.h.call(
        forge::pr_write_tool(),
        {{"action", "reply"},
         {"replies",
          boost::json::array{
              boost::json::object{{"thread_id", "PRRT_1"}, {"body", "done"}},
              boost::json::object{{"thread_id", "PRRT_2"}, {"body", "ok"}, {"resolve", false}}}}});
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "2 of 2 replies posted"));
    CHECK(has(r.content, "PRRT_2: posted"));
}

TEST_CASE("digest_log keeps error windows once, then the tail", "[tools][forge]") {
    const auto d = forge::digest_log(gh_fixture("job_log.txt"));
    CHECK(has(d, "error lines:\n"));
    CHECK(has(d, "tests/x_test.cpp:12: FAILED: REQUIRE( add(1, 1) == 3 )"));
    CHECK(has(d, "##[error]Process completed with exit code 1."));
    CHECK_FALSE(has(d, "2026-12-14T10:02:00")); // timestamps stripped
    CHECK(has(d, "step output 116"));           // 5 lines of context before line 121
    CHECK(has(d, "last 100 lines:"));
    CHECK(has(d, "step output 199"));
    // the windows reach into the last 100 lines: printed there, once
    CHECK(has(d, "(all in the last lines below)"));
    const auto first = d.find("with expansion: 2 == 3");
    CHECK(d.find("with expansion: 2 == 3", first + 1) == std::string::npos);
    // an early window stays above the tail; one inside the tail is printed only there
    CHECK(forge::digest_log("a\nerror x\nb\nc\nd\ne\nf\nerror y\n", 1, 2) ==
          "error lines:\na\nerror x\nb\nlast 2 lines:\nf\nerror y");
    CHECK(has(forge::digest_log("all good\nfine\n"), "(none matched"));
}

TEST_CASE("pr logs digests every failed job of the PR and saves the full log", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_failing.json"));
    f.gh.on({"actions/jobs/102/logs"},
            {.exit_code = 0, .out = gh_fixture("job_log.txt"), .err = {}});
    const auto r = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "== test (run 9001, job 102)"));
    CHECK(has(r.content, "FAILED: REQUIRE"));
    const auto saved = f.h.dir.path() / "tmp" / "lol" / "ci" / "9001-102-test.log";
    CHECK(has(r.content, "full log: " + saved.string()));
    CHECK(std::filesystem::file_size(saved) > 1000);
    CHECK(f.gh.count("actions/jobs/101/logs") == 0); // only failed jobs
}

TEST_CASE("pr logs reads a coloured log, with gh of today and an older one", "[tools][forge]") {
    const std::string log =
        "2026-12-14T10:00:01.1234567Z \x1b[36;1mctest --preset debug\x1b[0m\r\n"
        "2026-12-14T10:00:02.1234567Z \x1b[31merror: \x1b[1mparser\x1b[22m.cpp\n"
        "\x1b]8;;https://example.com\x1b\\link\x1b]8;;\x07 \x1b(Bdone\x1b[K\n";
    const bool today = GENERATE(true, false);
    CAPTURE(today);
    ForgeHarness f;
    f.gh.guards_escapes = today;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_failing.json"));
    f.gh.on({"actions/jobs/102/logs"}, {.exit_code = 0, .out = log, .err = {}});
    const auto r = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"pr", 12}});
    CAPTURE(r.content);
    CHECK(has(r.content, "error: parser.cpp\n"));
    CHECK(has(r.content, "link done"));
    CHECK_FALSE(has(r.content, "\x1b"));
    CHECK(f.gh.count("actions/jobs/102/logs") == (today ? 1 : 2));
    std::ifstream saved(f.h.dir.path() / "tmp" / "lol" / "ci" / "9001-102-test.log");
    const std::string full{std::istreambuf_iterator<char>(saved), std::istreambuf_iterator<char>()};
    CHECK(has(full, "ctest --preset debug\n"));
    CHECK_FALSE(has(full, "\x1b"));
}

TEST_CASE("pr logs says why gh failed, and asks again only about an unknown flag",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_failing.json"));
    f.gh.on({"actions/jobs/102/logs"}, {.exit_code = 1, .out = {}, .err = "gh: HTTP 410\n"});
    const auto r = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"pr", 12}});
    CHECK(has(r.content, "log unavailable: "));
    CHECK(has(r.content, "gh: HTTP 410"));
    CHECK(f.gh.count("actions/jobs/102/logs") == 1);
}

TEST_CASE("plain_text leaves nothing a terminal would obey", "[tools][forge]") {
    CHECK(forge::plain_text("a\x1b[2J\x1b[1;31mb\x1b[0m\tc\n") == "ab\tc\n");
    CHECK(forge::plain_text("a\x1b]0;title\x07"
                            "b\x1b]52;c;eA==\x1b\\c") == "abc");
    CHECK(forge::plain_text("a\x1bPq#0\x1b\\b\x1b_x\x1b\\c\x1b(0d\x1b=e\x1b"
                            "7f") == "abcdef");
    CHECK(forge::plain_text("a\xc2\x9b"
                            "31mb\xc2\x9dt\x07"
                            "c\xc2\x85"
                            "d") == "abcd"); // 8-bit forms
    CHECK(forge::plain_text(std::string{"a\a\b\x7f"
                                        "b\0c",
                                        7}) == "abc");
    CHECK(forge::plain_text("10%\r20%\r\nok\r\n") == "10%\n20%\nok\n");
    CHECK(forge::plain_text("a\x1b]never closed\nnext") == "a\nnext"); // the rest is not lost
    CHECK(forge::plain_text("a\x1b]never closed\rerror: b") == "a\nerror: b");
    CHECK(forge::plain_text("a\x1b]0;t\x1b[31merror: b\n") == "aerror: b\n");
    CHECK(forge::plain_text("a\x1b(\nerror: b") == "a\nerror: b");
    CHECK(forge::plain_text("a\x1b(é") == "aé");
    CHECK(forge::plain_text("a\x1b") == "a");
    CHECK(forge::plain_text("a\x1b[31") == "a");
    // Taking one out makes no other.
    CHECK(forge::plain_text("a\xc2\x1b[m\a\x9b"
                            "31mb") == "a\xc2"
                                       "31mb");
    CHECK(forge::plain_text("é 漢 ✗ 🎉 \xff") == "é 漢 ✗ 🎉 \xff");
    CHECK(forge::plain_text("\xe0\x9f\xa0 \xed\xa0\x80 \xf0\x8f\x80\x80 \xf4\x90\x80\x80") ==
          "\xe0\xa0 \xed\xa0 \xf0 \xf4"); // these only look like characters
    // A control byte of an 8-bit terminal, in no character: what it starts is only text then.
    CHECK(forge::plain_text("a\x9b"
                            "31mb\xe2\x9c") == "a31mb\xe2");
}

TEST_CASE("pr logs by run finds a failed job on the second page of jobs", "[tools][forge]") {
    ForgeHarness f;
    boost::json::array first;
    for (int i = 0; i < 100; ++i) {
        first.push_back(boost::json::object{
            {"id", 1000 + i}, {"name", std::format("shard {}", i)}, {"conclusion", "success"}});
    }
    f.gh.on_json(
        {"actions/runs/4242/jobs", "&page=1"},
        boost::json::serialize(boost::json::object{{"total_count", 101}, {"jobs", first}}));
    f.gh.on_json(
        {"actions/runs/4242/jobs", "&page=2"},
        R"({"total_count":101,"jobs":[{"id":2000,"name":"late","conclusion":"failure"}]})");
    f.gh.on({"actions/jobs/2000/logs"}, {.exit_code = 0, .out = "error: boom\n", .err = {}});
    const auto r = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"run", 4242}});
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "== late (run 4242, job 2000)"));
    CHECK(f.gh.count("actions/runs/4242/jobs") == 2);
}

TEST_CASE("pr logs keeps the logs of jobs whose names sanitize alike apart", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"actions/runs/4242/jobs"},
                 R"json({"total_count":2,"jobs":[
                     {"id":601,"name":"lint (a)","conclusion":"failure"},
                     {"id":602,"name":"lint [a]","conclusion":"failure"}]})json");
    f.gh.on({"actions/jobs/601/logs"}, {.exit_code = 0, .out = "first\n", .err = {}});
    f.gh.on({"actions/jobs/602/logs"}, {.exit_code = 0, .out = "second\n", .err = {}});
    const auto r = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"run", 4242}});
    REQUIRE_FALSE(r.is_error);
    const auto dir = f.h.dir.path() / "tmp" / "lol" / "ci";
    std::size_t logs = 0;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        CHECK(e.path().filename().string().starts_with("4242-60"));
        ++logs;
    }
    CHECK(logs == 2);
}

TEST_CASE("pr logs by run filters jobs by name", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"actions/runs/4242/jobs"}, gh_fixture("run_jobs.json"));
    f.gh.on({"actions/jobs/501/logs"}, {.exit_code = 0, .out = "build ok\n", .err = {}});
    f.gh.on({"actions/jobs/502/logs"},
            {.exit_code = 1, .out = "", .err = "HTTP 410: logs expired"});
    auto r = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"run", 4242}});
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "== test (ubuntu) (run 4242, job 502)"));
    CHECK(has(r.content, "log unavailable"));
    CHECK(has(r.content, "logs expired"));
    CHECK_FALSE(has(r.content, "== build"));
    r = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"run", 4242}, {"job", "BUILD"}});
    CHECK(has(r.content, "== build (run 4242, job 501)"));
}

TEST_CASE("pr_write create opens a ready PR unless draft is asked", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on(
        {"pr", "create"},
        {.exit_code = 0,
         .out =
             "Creating pull request for feat into main\n\nhttps://github.com/acme/widget/pull/57\n",
         .err = {}});
    auto r =
        f.h.call(forge::pr_write_tool(),
                 {{"action", "create"}, {"title", "feat: x"}, {"body", "why"}, {"base", "main"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "created PR #57 https://github.com/acme/widget/pull/57"));
    CHECK(f.gh.count("--draft") == 0);
    CHECK(f.gh.count("--title feat: x --body-file") == 1);
    CHECK(f.gh.count("--base main") == 1);
    // the body file is gone after the call
    CHECK_FALSE(
        std::filesystem::exists(f.h.dir.path() / "tmp" / "lol" / "gh" / "pr-body-call_1.md"));
    r = f.h.call(forge::pr_write_tool(),
                 {{"action", "create"}, {"title", "t"}, {"body", "b"}, {"draft", true}});
    CHECK(has(r.content, "(draft)"));
    CHECK(f.gh.count("--draft") == 1);
}

TEST_CASE("pr_write refuses a body with a local home path before posting", "[tools][forge]") {
    ForgeHarness f;
    const auto body = std::string("bin/check said:\n/ho") + "me/alice/lol/tmp/lol/check/log";
    const auto r = f.h.call(forge::pr_write_tool(),
                            {{"action", "create"}, {"title", "feat: x"}, {"body", body}});
    CHECK(r.is_error);
    CHECK(has(r.content, "not posted"));
    CHECK(has(r.content, "line 3"));
    CHECK(f.gh.count("pr create") == 0);
    const auto reply = f.h.call(
        forge::pr_write_tool(),
        {{"action", "reply"},
         {"replies",
          boost::json::array{boost::json::object{{"thread_id", "PRRT_1"}, {"body", body}}}}});
    CHECK(reply.is_error);
    CHECK(has(reply.content, "not posted (reply to PRRT_1)"));
    CHECK(f.gh.count("addPullRequestReviewThreadReply") == 0);
}

TEST_CASE("pr_write create without a url in gh's output is an error", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on({"pr", "create"}, {.exit_code = 0, .out = "something unexpected", .err = {}});
    const auto r =
        f.h.call(forge::pr_write_tool(), {{"action", "create"}, {"title", "t"}, {"body", "b"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "no PR url"));
}

TEST_CASE("gh output past the capture cap is an error, never a prefix passed off as whole",
          "[tools][forge][slow]") {
    lol::test::TempDir dir;
    const auto bin = dir.path() / "bin";
    std::filesystem::create_directories(bin);
    {
        std::ofstream gh(bin / "gh");
        gh << "#!/bin/sh\nhead -c 34000000 /dev/zero\n"; // past the 32 MiB cap
    }
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    const char* path_env = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe): no threads yet
    const std::string old_path = path_env != nullptr ? path_env : "";
    ::setenv("PATH", (bin.string() + ":" + old_path).c_str(), 1); // NOLINT(concurrency-mt-unsafe)
    boost::asio::io_context io;
    forge::ProcessGhRunner gh(dir.path() / "scratch");
    const auto r = lol::test::run(io, gh.run({"api", "x"}, {}, dir.path()));
    ::setenv("PATH", old_path.c_str(), 1); // NOLINT(concurrency-mt-unsafe)
    REQUIRE_FALSE(r);
    CHECK(has(r.error(), "was cut"));
}

namespace {

// Reads the --body-file only after a while, as a real gh does once it has started.
class SlowBodyGh final : public forge::GhRunner {
public:
    std::vector<std::string> bodies;

    boost::asio::awaitable<std::expected<forge::GhOutput, std::string>>
    run(std::vector<std::string> args,
        std::string_view /*stdin_data*/,
        const std::filesystem::path& /*cwd*/) override {
        boost::asio::steady_timer t(co_await boost::asio::this_coro::executor,
                                    std::chrono::milliseconds(50));
        co_await t.async_wait(boost::asio::use_awaitable);
        const auto at = std::ranges::find(args, "--body-file");
        std::ifstream f(*(at + 1));
        bodies.emplace_back(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        co_return forge::GhOutput{
            .exit_code = 0, .out = "https://github.com/acme/widget/pull/5\n", .err = {}};
    }
};

constexpr std::string_view kOldHead = "0123456789abcdef0123456789abcdef01234567";
constexpr std::string_view kHead = "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678";

// A review bot's latest review: of commit `oid`, where its app ran `runs` checks of its own.
boost::json::object
bot_review(std::string_view oid, int runs = 1, std::string_view login = "revue") {
    return {{"author", {{"__typename", "Bot"}, {"login", login}}},
            {"commit",
             {{"oid", oid},
              {"checkSuites",
               {{"nodes",
                 boost::json::array{boost::json::object{
                     {"app", {{"slug", login}}},
                     {"status", runs > 0 ? "COMPLETED" : "QUEUED"},
                     {"conclusion",
                      runs > 0 ? boost::json::value("SUCCESS") : boost::json::value()}}}}}}}}};
}

boost::json::object user_review(std::string_view oid) {
    auto r = bot_review(oid);
    r["author"] = boost::json::object{{"__typename", "User"}, {"login", "revue"}};
    return r;
}

// The bot's own check run on the head.
boost::json::object bot_check(std::string_view conclusion) {
    return {{"__typename", "CheckRun"},
            {"name", "revue"},
            {"status", "COMPLETED"},
            {"conclusion", conclusion},
            {"startedAt", "2026-12-14T10:00:00Z"},
            {"completedAt", "2026-12-14T10:04:00Z"},
            {"databaseId", 300},
            {"checkSuite", {{"app", {{"slug", "revue"}}}, {"workflowRun", nullptr}}},
            {"steps", {{"totalCount", 0}}}};
}

// status_green.json with this PR's reviews, the repo's merged PRs (one review list each, all
// with head kOldHead) and an extra check.
struct ReviewCase {
    boost::json::array here;
    std::vector<boost::json::array> merged;
    std::optional<boost::json::object> check;
    std::string_view opened = "2026-12-14T09:58:00Z";

    [[nodiscard]] std::string json() const {
        auto v = boost::json::parse(gh_fixture("status_green.json"));
        auto& repo = v.at("data").at("repository").as_object();
        auto& pr = repo.at("pullRequest").as_object();
        pr["createdAt"] = opened;
        pr["latestReviews"] = boost::json::object{{"nodes", here}};
        boost::json::array recent;
        for (const auto& reviews : merged) {
            recent.push_back(boost::json::object{{"headRefOid", kOldHead},
                                                 {"latestReviews", {{"nodes", reviews}}}});
        }
        if (check) {
            pr.at("commits")
                .at("nodes")
                .as_array()
                .back()
                .at("commit")
                .at("statusCheckRollup")
                .at("contexts")
                .at("nodes")
                .as_array()
                .push_back(*check);
        }
        repo["recent"] = boost::json::object{{"nodes", recent}};
        return boost::json::serialize(v);
    }
};

std::string status_of(const ReviewCase& c, std::string_view now = "2026-12-14T10:05:00Z") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, c.json());
    (void)f.h.call(forge::pr_tool(), {{"pr", 12}}); // lol first sees the head at 10:05
    f.gh.state().now = [t = lol::test::must(forge::parse_time(now))] { return t; };
    return f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
}

} // namespace

TEST_CASE("two pr_create calls with one call id each post their own body", "[tools][forge]") {
    ToolHarness h;
    SlowBodyGh gh;
    h.services.gh = &gh;
    // subagents share the scratch dir, and some providers number call ids per answer ("call_0")
    auto a = h.ctx();
    auto b = h.ctx();
    a.call_id = b.call_id = "call_0";
    const auto tool = forge::pr_write_tool();
    const boost::json::object first{{"action", "create"}, {"title", "t"}, {"body", "first"}};
    const boost::json::object second{{"action", "create"}, {"title", "t"}, {"body", "second"}};
    boost::asio::co_spawn(h.io, tool.run(first, a), boost::asio::detached);
    boost::asio::co_spawn(h.io, tool.run(second, b), boost::asio::detached);
    h.io.restart();
    h.io.run();
    std::ranges::sort(gh.bodies);
    CHECK(gh.bodies == std::vector<std::string>{"first", "second"});
}

TEST_CASE("a head its review bot has not reviewed yet is not green", "[tools][forge]") {
    const boost::json::array reviewed{bot_review(kOldHead)};
    SECTION("the bot reviews this repo's PRs and has not registered here yet") {
        const auto s = status_of({.here = {}, .merged = {reviewed, reviewed, {}}, .check = {}});
        CHECK(has(s, "verdict: pending"));
        CHECK(has(s, "revue"));
    }
    SECTION("the bot reviewed an older head of this PR") {
        const auto s = status_of({.here = reviewed, .merged = {}, .check = {}});
        CHECK(has(s, "verdict: pending"));
        CHECK(has(s, "revue"));
    }
    SECTION("the bot's check ended NEUTRAL without a review of this head") {
        const auto s =
            status_of({.here = reviewed, .merged = {reviewed}, .check = bot_check("NEUTRAL")});
        CHECK(has(s, "verdict: pending"));
        CHECK(has(s, "without a review of this head"));
    }
    SECTION("15 minutes later lol is to review it, naming the bot, never green") {
        const auto s =
            status_of({.here = {}, .merged = {reviewed}, .check = {}}, "2026-12-14T10:21:00Z");
        CHECK(has(s, "verdict: unreviewed"));
        CHECK(has(s, "revue"));
    }
}

TEST_CASE("a bot's review of the head counts before its check registers there", "[tools][forge]") {
    const boost::json::array reviewed{bot_review(kOldHead)};
    const auto s =
        status_of({.here = {bot_review(kHead, 0)}, .merged = {reviewed, reviewed}, .check = {}});
    CHECK(has(s, "verdict: green"));
}

TEST_CASE("a bot is the same with or without GitHub's [bot] suffix", "[tools][forge]") {
    const auto suffixed = [](std::string_view oid, int runs) {
        auto r = bot_review(oid, runs);
        r.at("author").at("login") = "revue[bot]"; // the app's slug stays "revue"
        return r;
    };
    const auto waiting = status_of({.here = {suffixed(kOldHead, 1)}, .merged = {}, .check = {}});
    CHECK(has(waiting, "verdict: pending"));
    CHECK(has(
        status_of({.here = {suffixed(kOldHead, 1)}, .merged = {}, .check = bot_check("SUCCESS")}),
        "verdict: green"));
    CHECK(has(
        status_of({.here = {suffixed(kHead, 0)}, .merged = {{bot_review(kOldHead)}}, .check = {}}),
        "verdict: green"));
}

TEST_CASE("a bot's earlier review with its check still counts after one without",
          "[tools][forge]") {
    auto v = boost::json::parse(
        ReviewCase{.here = {bot_review("feed", 0)}, .merged = {}, .check = {}}.json());
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    pr["reviews"] = boost::json::object{
        {"nodes", boost::json::array{bot_review(kOldHead), bot_review("feed", 0)}}};
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CHECK(has(s, "verdict: pending"));
    CHECK(has(s, "revue"));
}

TEST_CASE("the review history is the five PRs merged last, whatever their order",
          "[tools][forge]") {
    const boost::json::array reviewed{bot_review(kOldHead)};
    ReviewCase c{.here = {}, .merged = {}, .check = {}};
    c.merged.assign(5, {}); // merged long ago, commented on today: listed first
    c.merged.insert(c.merged.end(), 5, reviewed);
    auto v = boost::json::parse(c.json());
    auto& prs = v.at("data").at("repository").at("recent").at("nodes").as_array();
    for (std::size_t i = 0; i < prs.size(); ++i) {
        prs[i].as_object()["mergedAt"] = std::format("2026-12-{:02}T10:00:00Z", i + 1);
    }
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CHECK(has(s, "verdict: pending"));
    CHECK(has(s, "5 of the last 5 merged PRs"));
}

TEST_CASE("older merged PRs touched today do not hide the ones merged last", "[tools][forge]") {
    const auto pr = [](std::string_view merged_at, const boost::json::array& reviews) {
        return boost::json::object{{"mergedAt", merged_at},
                                   {"updatedAt", "2026-12-14T09:00:00Z"},
                                   {"headRefOid", kOldHead},
                                   {"latestReviews", {{"nodes", reviews}}}};
    };
    boost::json::array touched; // a bot that locks old PRs filled the first page
    boost::json::array newest;
    for (int i = 0; i < 10; ++i) {
        touched.push_back(pr("2026-01-01T10:00:00Z", {}));
        newest.push_back(pr("2026-12-13T10:00:00Z", {bot_review(kOldHead)}));
    }
    const auto page = [](const boost::json::array& prs, bool more) {
        return boost::json::object{{"pageInfo", {{"hasNextPage", more}, {"endCursor", "PAGE2"}}},
                                   {"nodes", prs}};
    };
    auto first = boost::json::parse(ReviewCase{.here = {}, .merged = {}, .check = {}}.json());
    first.at("data").at("repository").as_object()["recent"] = page(touched, true);
    const boost::json::object second{{"data", {{"repository", {{"recent", page(newest, false)}}}}}};
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(first));
    f.gh.on_json({"api", "graphql", "cursor=PAGE2"}, boost::json::serialize(second));
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CHECK(has(s, "verdict: pending"));
    CHECK(has(s, "5 of the last 5 merged PRs"));

    auto partial = second; // the page GitHub could only answer in part proves nothing
    partial["errors"] = boost::json::array{boost::json::object{{"message", "timed out"}}};
    ForgeHarness g;
    g.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(first));
    g.gh.on_json({"api", "graphql", "cursor=PAGE2"}, boost::json::serialize(partial));
    const auto r = g.h.call(forge::pr_tool(), {{"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "partial data"));
}

TEST_CASE("evidence cut short never reads as green while a review bot may be in it",
          "[tools][forge]") {
    const auto cut = [](boost::json::value& list) {
        list.as_object()["pageInfo"] =
            boost::json::object{{"hasNextPage", true}, {"endCursor", "PAGE2"}};
    };
    auto v = boost::json::parse(ReviewCase{.here = {}, .merged = {}, .check = {}}.json());
    auto& repo = v.at("data").at("repository").as_object();
    const auto verdict = [&v, &repo] {
        ForgeHarness f;
        f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
        f.gh.on_json({"api", "graphql", "cursor=PAGE2"},
                     boost::json::serialize(boost::json::object{
                         {"data", {{"repository", {{"recent", repo.at("recent")}}}}}}));
        return f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    };
    SECTION("every page of merged PRs was touched after the last merges") {
        auto& recent = repo.at("recent");
        for (int i = 0; i < 10; ++i) {
            recent.at("nodes").as_array().push_back(
                boost::json::object{{"mergedAt", "2026-01-01T10:00:00Z"},
                                    {"updatedAt", "2026-12-14T09:00:00Z"},
                                    {"headRefOid", kOldHead},
                                    {"latestReviews", {{"nodes", boost::json::array{}}}}});
        }
        cut(recent);
        CHECK(has(verdict(), "verdict: green")); // a repo without a review bot is not held up
        recent.at("nodes").as_array().back().at("latestReviews").at("nodes") =
            boost::json::array{bot_review(kOldHead)};
        const auto s = verdict();
        CHECK(has(s, "verdict: pending"));
        CHECK(has(s, "revue"));
    }
    SECTION("the PR has more reviewers than were read") {
        cut(repo.at("pullRequest").at("latestReviews"));
        const auto s = verdict();
        CHECK(has(s, "verdict: pending"));
        CHECK(has(s, "past the first 50"));
    }
    SECTION("merged PRs had more reviewers than were read") {
        const auto merged = [&cut](const boost::json::array& reviews, bool more) {
            boost::json::object pr{{"headRefOid", kOldHead},
                                   {"latestReviews", {{"nodes", reviews}}}};
            if (more) {
                cut(pr["latestReviews"]);
            }
            return pr;
        };
        const boost::json::array seen{bot_review(kOldHead)};
        auto& prs = repo.at("recent").at("nodes").as_array();
        prs = {merged(seen, false),
               merged(seen, false),
               merged({}, true),
               merged({}, false),
               merged({}, false)};
        CHECK(has(verdict(), "verdict: pending")); // two seen, and it may be the third's 51st
        prs = {merged({}, true),
               merged({}, true),
               merged({}, true),
               merged({}, false),
               merged({}, false)};
        CHECK(has(verdict(), "past the first 50")); // one never read may have a majority
        prs = {merged({}, true),
               merged({}, true),
               merged({}, false),
               merged({}, false),
               merged({}, false)};
        CHECK(has(verdict(), "verdict: green")); // no bot can have one
        prs = {merged(seen, true),
               merged({}, true),
               merged({}, false),
               merged({}, false),
               merged({}, false)};
        CHECK(has(verdict(), "verdict: green")); // seen on a cut list: still one PR, not two
    }
    SECTION("the commit a bot reviewed has more check suites than were read") {
        auto review = bot_review(kOldHead, 0);
        cut(review.at("commit").at("checkSuites"));
        repo.at("pullRequest").at("latestReviews").at("nodes") = boost::json::array{review};
        CHECK(has(verdict(), "verdict: pending"));
    }
}

TEST_CASE("pr_merge refuses a head its review bot has not reviewed", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"},
                 ReviewCase{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}}.json());
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE("the wait for a review bot starts when the other checks finish", "[tools][forge]") {
    // some bots start only on green CI: here it finished at 10:20, long after the push
    auto late = bot_check("SUCCESS");
    late["name"] = "slow-ci";
    late["completedAt"] = "2026-12-14T10:20:00Z";
    late["checkSuite"] = boost::json::object{{"app", {{"slug", "github-actions"}}},
                                             {"workflowRun", {{"databaseId", 9001}}}};
    const ReviewCase c{.here = {}, .merged = {{bot_review(kOldHead)}}, .check = late};
    CHECK(has(status_of(c, "2026-12-14T10:34:00Z"), "verdict: pending"));
    const auto s = status_of(c, "2026-12-14T10:36:00Z");
    CHECK(has(s, "verdict: unreviewed"));
    CHECK(has(s, "revue"));                                 // who is missing
    CHECK(has(s, "1 of the last 1 merged PRs"));            // why it is expected
    CHECK(has(s, "have a `review` agent review the diff")); // the way on
}

namespace {

// pr_write merge on this status at `now`, after a pr status at 10:05, saying that lol reviewed
// `reviewed` itself.
lol::tools::ToolResult
self_reviewed(const std::string& status, std::string_view now, std::string_view reviewed = kHead) {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, status);
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr view 12"}, R"({"state":"MERGED","mergeCommit":{"oid":"feed"},"url":"u"})");
    (void)f.h.call(forge::pr_tool(), {{"pr", 12}});
    f.gh.state().now = [t = lol::test::must(forge::parse_time(now))] { return t; };
    auto r =
        f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}, {"reviewed", reviewed}});
    CHECK(r.is_error == (f.gh.count("pr merge") == 0));
    // a required check that turns red after the status was read must still stop the merge
    CHECK(f.gh.count("--admin") == 0);
    return r;
}

constexpr std::string_view kLater = "2026-12-14T10:30:00Z"; // past the 15 minutes

} // namespace

TEST_CASE("a review by lol never outruns a bot that may still start", "[tools][forge]") {
    const ReviewCase missing{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}};
    // checks finished at 10:03:12: not the moment CI turns green
    const auto early = self_reviewed(missing.json(), "2026-12-14T10:08:00Z");
    CHECK(early.is_error);
    CHECK(has(early.content, "verdict: pending"));
    CHECK(has(early.content, "11 min left"));
    const auto merged = self_reviewed(missing.json(), kLater);
    CHECK_FALSE(merged.is_error);
    CHECK(has(merged.content, "without the review of revue")); // the report must say so
}

TEST_CASE("a queued merge without the bot's review is not reported as merged", "[tools][forge]") {
    ForgeHarness f;
    f.gh.state().now = [t = lol::test::must(forge::parse_time(kLater))] { return t; };
    f.gh.on_json({"api", "graphql", "number=12"},
                 ReviewCase{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}}.json());
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr view 12"}, R"({"state":"OPEN","mergeCommit":null,"url":"u"})");
    const auto r =
        f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}, {"reviewed", kHead}});
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "not merged yet"));
    CHECK(has(r.content, "without the review of revue"));
    CHECK_FALSE(has(r.content, "merged without"));
}

TEST_CASE("a review by lol counts for the head it was of", "[tools][forge]") {
    const ReviewCase missing{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}};
    for (const auto reviewed : {std::string_view{}, kOldHead, kHead.substr(0, 8)}) {
        CAPTURE(reviewed);
        const auto r = self_reviewed(missing.json(), kLater, reviewed);
        CHECK(r.is_error);
        CHECK(has(r.content, "nobody reviewed this head"));
    }
    CHECK_FALSE(self_reviewed(missing.json(), kLater).is_error);
    // a green head needs none, and the result does not claim one
    const ReviewCase green{.here = {bot_review(kHead)}, .merged = {}, .check = {}};
    const auto r = self_reviewed(green.json(), kLater, {});
    CHECK_FALSE(r.is_error);
    CHECK_FALSE(has(r.content, "without the review"));
}

TEST_CASE("every missing review bot is named, in the verdict and after the merge",
          "[tools][forge]") {
    const ReviewCase two{.here = {bot_review(kOldHead), bot_review(kOldHead, 1, "second-eye")},
                         .merged = {},
                         .check = bot_check("NEUTRAL")};
    for (const auto now : {std::string_view("2026-12-14T10:08:00Z"), kLater}) {
        const auto s = status_of(two, now);
        CAPTURE(s);
        CHECK(has(s, "revue: its check ended NEUTRAL without a review of this head"));
        CHECK(has(s, "second-eye: it has not started on this head"));
    }
    CHECK(
        has(self_reviewed(two.json(), kLater).content, "without the review of revue, second-eye"));
}

TEST_CASE("the wait for a review bot does not start over in a new session", "[tools][forge]") {
    ForgeHarness f; // lol first sees this head at 10:30, 26 min after its checks finished
    f.gh.state().now = [t = lol::test::must(forge::parse_time(kLater))] { return t; };
    ReviewCase c{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}};
    f.gh.on_json({"api", "graphql", "number=12"}, c.json());
    CHECK(has(f.h.call(forge::pr_tool(), {{"pr", 12}}).content, "verdict: unreviewed"));
    // but a PR opened a moment ago on an old, checked commit gives its bot the full wait
    c.opened = "2026-12-14T10:28:00Z";
    CHECK(has(status_of(c, kLater), "13 min left"));
}

TEST_CASE("a review by lol replaces the missing bot review and nothing else", "[tools][forge]") {
    const ReviewCase missing{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}};
    auto red = missing;
    red.check = bot_check("FAILURE");
    red.check->at("name") = "test-2";
    red.check->at("steps") = boost::json::object{{"totalCount", 4}};
    CHECK(self_reviewed(red.json(), kLater).is_error);
    auto v = boost::json::parse(missing.json());
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    pr["reviewDecision"] = "CHANGES_REQUESTED";
    CHECK(self_reviewed(boost::json::serialize(v), kLater).is_error);
    pr["reviewDecision"] = "APPROVED";
    pr["reviewThreads"] = boost::json::object{
        {"nodes", boost::json::array{boost::json::object{{"isResolved", false}}}}};
    CHECK(self_reviewed(boost::json::serialize(v), kLater).is_error);
    pr["reviewThreads"] = boost::json::object{{"nodes", boost::json::array{}}};
    CHECK_FALSE(self_reviewed(boost::json::serialize(v), kLater).is_error);
    pr["reviewDecision"] = "REVIEW_REQUIRED"; // GitHub wants a person's
    const auto refused = self_reviewed(boost::json::serialize(v), kLater);
    CHECK(refused.is_error);
    CHECK(has(refused.content, "report the block"));
}

TEST_CASE("the review rule never holds back a PR without a pending review", "[tools][forge]") {
    const boost::json::array old{bot_review(kOldHead)};
    const auto green = [](const ReviewCase& c) { return has(status_of(c), "verdict: green"); };
    // no review bot at all, and a NEUTRAL check from an ordinary app
    CHECK(green({.here = {}, .merged = {{}, {}, {}}, .check = {}}));
    CHECK(green({.here = {}, .merged = {}, .check = bot_check("NEUTRAL")}));
    // this head is reviewed, whatever word the bot's check ended with
    CHECK(green({.here = {bot_review(kGreenHead)}, .merged = {old}, .check = {}}));
    CHECK(
        green({.here = {bot_review(kGreenHead)}, .merged = {old}, .check = bot_check("NEUTRAL")}));
    // the bot's own check passed on this head: some bots post no review when they find nothing
    CHECK(green({.here = old, .merged = {old}, .check = bot_check("SUCCESS")}));
    // a bot without a check of its own reviews once and is not asked again
    CHECK(green(
        {.here = {bot_review(kOldHead, 0)}, .merged = {{bot_review(kOldHead, 0)}}, .check = {}}));
    // people are reviewDecision's business
    CHECK(
        green({.here = {user_review(kOldHead)}, .merged = {{user_review(kOldHead)}}, .check = {}}));
    // a bot that reviewed only a minority of the recent PRs is not expected
    CHECK(green({.here = {}, .merged = {old, {}, {}}, .check = {}}));
}

// ---- what review bots really leave (recorded from public PRs) ------------------------------

namespace {

// ReviewCase's response with more of the PR's fields, and with comments on its merged PRs.
std::string with_words(const ReviewCase& c,
                       boost::json::array said,
                       boost::json::array comments,
                       boost::json::array usual_comments = {}) {
    auto v = boost::json::parse(c.json());
    auto& repo = v.at("data").at("repository").as_object();
    auto& pr = repo.at("pullRequest").as_object();
    pr["said"] = boost::json::object{{"nodes", std::move(said)}};
    pr["comments"] = boost::json::object{{"nodes", std::move(comments)}};
    std::int64_t number = 7;
    for (auto& merged : repo.at("recent").at("nodes").as_array()) {
        merged.as_object()["number"] = number++;
        merged.as_object()["comments"] = boost::json::object{{"nodes", usual_comments}};
    }
    return boost::json::serialize(v);
}

boost::json::object words(std::string_view body, std::string_view login = "revue") {
    return {{"author", {{"__typename", "Bot"}, {"login", login}}},
            {"updatedAt", "2026-12-14T10:04:00Z"},
            {"body", body}};
}

// The same as the body of a review of `oid`.
boost::json::object review_words(std::string_view body, std::string_view oid = kHead) {
    auto r = words(body);
    r["commit"] = boost::json::object{{"oid", oid}};
    return r;
}

// GitHub's wrapper around an answer in a thread.
boost::json::object reply(boost::json::object review) {
    review["comments"] = boost::json::object{
        {"nodes", boost::json::array{boost::json::object{{"replyTo", {{"id", "PRRC_1"}}}}}}};
    return review;
}

struct Seen {
    ForgeHarness f;

    explicit Seen(const std::string& status, std::string_view now = "2026-12-14T10:05:00Z") {
        f.gh.on_json({"api", "graphql", "number=12"}, status);
        at(now);
    }

    void at(std::string_view now) {
        f.gh.state().now = [t = lol::test::must(forge::parse_time(now))] { return t; };
    }

    std::string status() { return f.h.call(forge::pr_tool(), {{"pr", 12}}).content; }
};

// The answer about what was written on one merged PR.
std::string last_pr(std::string_view list, boost::json::object said) {
    const boost::json::object pr{{list, {{"nodes", boost::json::array{std::move(said)}}}}};
    return boost::json::serialize(
        boost::json::object{{"data", {{"repository", {{"pullRequest", pr}}}}}});
}

std::string long_review() {
    return "I've found 2 issues: " + std::string(300, 'x');
}

constexpr std::string_view kNoQuota =
    "Bot was unable to review this pull request because the user who requested the review has "
    "insufficient remaining quota.";

} // namespace

TEST_CASE("recorded words of review bots: who refuses, who reviewed", "[tools][forge]") {
    const auto recorded = boost::json::parse(gh_fixture("bot_words.json"));
    REQUIRE(recorded.as_array().size() > 20);
    for (const auto& w : recorded.as_array()) {
        const std::string body{w.at("body").as_string()};
        CAPTURE(body);
        CHECK(forge::refusal(body).empty() != w.at("refuses").as_bool());
        if (w.at("from").as_string() == "comment") {
            CHECK(forge::speaks_of_review(body));
        }
    }
    CHECK_FALSE(forge::speaks_of_review("## Coverage report\nThanks! 81.2 % of lines, +0.3 %"));
    CHECK_FALSE(forge::speaks_of_review("Deploy preview ready: https://example.com"));
    // Files a real review skipped, further down, are no refusal.
    CHECK(forge::refusal("## Overview\n" + std::string(400, 'x') + "\nFiles not reviewed (2)")
              .empty());
}

TEST_CASE("a refusal posted as a review of the head is none, and ends the wait", "[tools][forge]") {
    const boost::json::array old{bot_review(kOldHead, 0)};
    Seen s(with_words({.here = {bot_review(kHead, 0)}, .merged = {old, old}, .check = {}},
                      {review_words(kNoQuota)},
                      {}));
    const auto status = s.status();
    CHECK(has(status, "verdict: unreviewed"));
    CHECK(has(status, "insufficient remaining quota"));
}

TEST_CASE("a check or comment that says so ends the wait too", "[tools][forge]") {
    const boost::json::array old{bot_review(kOldHead)};
    SECTION("a NEUTRAL check's title") {
        auto limited = bot_check("NEUTRAL");
        limited["title"] = "Review rate limited";
        Seen s(with_words({.here = {}, .merged = {old}, .check = limited}, {}, {}));
        CHECK(has(s.status(), "verdict: unreviewed"));
        limited["title"] = "Review summary";
        Seen other(with_words({.here = {}, .merged = {old}, .check = limited}, {}, {}));
        CHECK(has(other.status(), "verdict: pending"));
    }
    SECTION("a comment, unless it is older than the head or the head was reviewed") {
        const ReviewCase missing{.here = {}, .merged = {old}, .check = {}};
        const auto limit = words("> [!WARNING]\n> ## Review limit reached\n> more text");
        Seen s(with_words(missing, {}, {limit}));
        CHECK(has(s.status(), "verdict: unreviewed"));
        auto before = limit;
        before["updatedAt"] = "2026-01-01T10:00:00Z";
        Seen stale(with_words(missing, {}, {before}));
        CHECK(has(stale.status(), "verdict: pending"));
        Seen done(with_words({.here = {bot_review(kHead)}, .merged = {old}, .check = {}},
                             {review_words("Fine.")},
                             {limit}));
        CHECK(has(done.status(), "verdict: green"));
    }
}

TEST_CASE("a green check that says the review did not happen is no review", "[tools][forge]") {
    auto limited = bot_check("SUCCESS");
    limited["title"] = "Review rate limited";
    const boost::json::array old{bot_review(kOldHead)};
    Seen s(with_words({.here = old, .merged = {}, .check = limited}, {}, {}));
    const auto status = s.status();
    CHECK(has(status, "verdict: unreviewed"));
    CHECK(has(status, "review rate limited"));
    Seen done(with_words({.here = {bot_review(kHead)}, .merged = {}, .check = limited}, {}, {}));
    CHECK(has(done.status(), "verdict: green"));
}

TEST_CASE("a refusal of an earlier head is no sign of a review", "[tools][forge]") {
    const boost::json::array usual{bot_review(kOldHead, 0)};
    const ReviewCase none{.here = {}, .merged = {usual, usual}, .check = {}};
    auto before = words(kNoQuota);
    before["updatedAt"] = "2026-01-01T10:00:00Z";
    Seen comment(with_words(none, {}, {before}));
    comment.f.gh.on_json({"api", "graphql", "number=7"}, last_pr("reviews", words(long_review())));
    CHECK(has(comment.status(), "verdict: pending"));
    const ReviewCase refused{
        .here = {bot_review(kOldHead, 0)}, .merged = {usual, usual}, .check = {}};
    Seen review(with_words(refused, {review_words(kNoQuota, kOldHead)}, {}));
    review.f.gh.on_json({"api", "graphql", "number=7"}, last_pr("reviews", words(long_review())));
    CHECK(has(review.status(), "verdict: pending"));
}

TEST_CASE("a placeholder is no review yet", "[tools][forge]") {
    const boost::json::array usual{bot_review(kOldHead, 0)};
    const auto soon = words("<h3>Looking for bugs?</h3>\nCheck back in a few minutes. Revue's "
                            "review agents are on it.");
    Seen s(with_words({.here = {}, .merged = {usual, usual}, .check = {}}, {}, {soon}));
    s.f.gh.on_json({"api", "graphql", "number=7"}, last_pr("reviews", words(long_review())));
    CHECK(has(s.status(), "verdict: pending"));
}

TEST_CASE("an answer in a thread is no review of the head", "[tools][forge]") {
    const ReviewCase c{.here = {reply(bot_review(kHead))}, .merged = {}, .check = {}};
    auto v = boost::json::parse(c.json());
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    pr["reviews"] = boost::json::object{
        {"nodes", boost::json::array{bot_review(kOldHead), reply(bot_review(kHead))}}};
    CHECK(has(Seen(boost::json::serialize(v)).status(), "verdict: pending"));
}

TEST_CASE("what was said outside threads is named before a merge", "[tools][forge]") {
    const ReviewCase done{.here = {bot_review(kHead)}, .merged = {}, .check = {}};
    auto person = words("This breaks the import.", "ann");
    person.at("author").at("__typename") = "User";
    auto own = words("Ready.", "dev");
    own.at("author").at("__typename") = "User";
    own["viewerDidAuthor"] = true;
    Seen s(with_words(done,
                      {review_words("Outside the diff: a.cpp:3 leaks"), reply(review_words(""))},
                      {person, own, words("Coverage 81 %", "covers")}));
    const auto status = s.status();
    CHECK(has(status, "verdict: green"));
    CHECK(has(status, "said outside threads, by ann, revue: "));
    Seen quiet(with_words(done, {review_words("")}, {own}));
    CHECK_FALSE(has(quiet.status(), "said outside threads"));
}

TEST_CASE("a bot whose own check runs is waited for, but not for hours", "[tools][forge]") {
    auto running = bot_check("");
    running["status"] = "IN_PROGRESS";
    running["completedAt"] = nullptr;
    const ReviewCase c{.here = {bot_review(kOldHead)}, .merged = {}, .check = running};
    CHECK(has(status_of(c, "2026-12-14T10:22:00Z"), "its check is still running"));
    CHECK(has(status_of(c, "2026-12-14T10:22:00Z"), "verdict: pending"));
    CHECK(has(status_of(c, "2026-12-14T10:40:00Z"), "verdict: unreviewed"));
}

TEST_CASE("the jobs of CI are waited for, also where CI itself reviews", "[tools][forge]") {
    const auto with = [](std::string_view name, std::string_view status, std::int64_t run) {
        auto c = bot_check("SUCCESS");
        c["name"] = name;
        c["status"] = status;
        if (status != "COMPLETED") {
            c["conclusion"] = nullptr;
            c["completedAt"] = nullptr;
        }
        c.at("checkSuite").as_object()["workflowRun"] =
            run == 0 ? boost::json::value() : boost::json::object{{"databaseId", run}};
        return c;
    };
    const auto status = [](const boost::json::object& first, const boost::json::object& second) {
        auto v = boost::json::parse(
            ReviewCase{.here = {bot_review(kOldHead)}, .merged = {}, .check = first}.json());
        v.at("data")
            .at("repository")
            .at("pullRequest")
            .at("commits")
            .at("nodes")
            .as_array()
            .back()
            .at("commit")
            .at("statusCheckRollup")
            .at("contexts")
            .at("nodes")
            .as_array()
            .push_back(second);
        return Seen(boost::json::serialize(v)).status();
    };
    const auto ci = status(with("lint", "COMPLETED", 9), with("build", "IN_PROGRESS", 9));
    CHECK(has(ci, "verdict: pending"));
    CHECK(has(ci, "1 running: build"));
    // One of the bot's own two checks passed, the other still runs.
    const auto own = status(with("style", "COMPLETED", 0), with("bugs", "IN_PROGRESS", 0));
    CHECK(has(own, "verdict: pending"));
    CHECK(has(own, "its check is still running"));
}

TEST_CASE("a refusal beside a bot's other comment still counts", "[tools][forge]") {
    const ReviewCase none{.here = {}, .merged = {{}, {}}, .check = {}};
    const auto summary = words("Code Review Summary: failed");
    Seen s(with_words(none, {}, {summary, words(kNoQuota)}, {words("")}));
    CHECK(has(s.status(), "verdict: unreviewed"));
    // A green check that came after it counts for more.
    auto passed = bot_check("SUCCESS");
    passed["completedAt"] = "2026-12-14T10:04:30Z";
    Seen later(with_words(
        {.here = {bot_review(kOldHead)}, .merged = {}, .check = passed}, {}, {words(kNoQuota)}));
    CHECK(has(later.status(), "verdict: green"));
}

TEST_CASE("a bot that says here that it did not review counts as missing", "[tools][forge]") {
    const boost::json::array minority{bot_review(kOldHead)};
    auto limited = bot_check("SUCCESS");
    limited["title"] = "Review rate limited";
    // It comments on every PR and reviewed a minority of the merged heads.
    Seen s(with_words({.here = {}, .merged = {minority, {}, {}}, .check = limited},
                      {},
                      {words("## Review limit reached")},
                      {words("")}));
    const auto status = s.status();
    CHECK(has(status, "verdict: unreviewed"));
    CHECK(has(status, "expected because it answered on this PR"));
    const ReviewCase first{.here = {}, .merged = {}, .check = {}};
    Seen no_history(with_words(first, {}, {words(kNoQuota)}));
    CHECK(has(no_history.status(), "verdict: unreviewed"));
    Seen bugbot(with_words(first, {}, {words("Bugbot couldn't run - usage limit reached")}));
    CHECK(has(bugbot.status(), "verdict: unreviewed"));
    auto skipped = bot_check("NEUTRAL");
    skipped["title"] = "Review skipped";
    Seen title_only(with_words({.here = {}, .merged = {}, .check = skipped}, {}, {}));
    CHECK(has(title_only.status(), "verdict: green"));
    auto own = words("The bot did not review this head, so lol reviewed it itself.", "lol-runner");
    own["viewerDidAuthor"] = true;
    Seen mine(with_words(first, {}, {own}));
    CHECK(has(mine.status(), "verdict: green"));
    Seen preview(with_words(first, {}, {words("Preview deployment failed: quota exceeded")}));
    CHECK(has(preview.status(), "verdict: green"));
}

TEST_CASE("a deploy bot's \"Review skipped\" check makes it no reviewer", "[tools][forge]") {
    auto skipped = bot_check("NEUTRAL");
    skipped["title"] = "Review skipped";
    // It comments on every PR, with a preview link.
    const auto preview = words("Deployment ready: https://example.com/preview");
    Seen s(with_words(
        {.here = {}, .merged = {{}, {}, {}}, .check = skipped}, {}, {preview}, {preview}));
    s.f.gh.on_json({"api", "graphql", "number=7"}, last_pr("comments", preview));
    CHECK(has(s.status(), "verdict: green"));
}

TEST_CASE("where a bot reviews as github-actions, its green build is no review", "[tools][forge]") {
    auto build = bot_check("SUCCESS");
    build["name"] = "build";
    build.at("checkSuite").as_object()["workflowRun"] = boost::json::object{{"databaseId", 9}};
    const ReviewCase c{.here = {bot_review(kOldHead)}, .merged = {}, .check = build};
    CHECK(has(status_of(c), "verdict: pending"));
    CHECK(has(status_of(c, kLater), "verdict: unreviewed"));
}

TEST_CASE("a green CI job does not take back a refusal by github-actions", "[tools][forge]") {
    auto job = bot_check("SUCCESS");
    job["completedAt"] = "2026-12-14T10:04:30Z";
    job.at("checkSuite").as_object()["workflowRun"] = boost::json::object{{"databaseId", 9}};
    Seen s(with_words(
        {.here = {bot_review(kOldHead)}, .merged = {}, .check = job}, {}, {words(kNoQuota)}));
    CHECK(has(s.status(), "verdict: unreviewed"));
}

TEST_CASE("a job that waits for an approval does not hold back the merge", "[tools][forge]") {
    auto deploy = bot_check("");
    deploy["name"] = "deploy";
    deploy["status"] = "WAITING";
    deploy["completedAt"] = nullptr;
    deploy.at("checkSuite") = boost::json::object{{"app", {{"slug", "github-actions"}}},
                                                  {"workflowRun", {{"databaseId", 9}}}};
    const ReviewCase c{.here = {}, .merged = {}, .check = deploy};
    const auto status = status_of(c);
    CHECK(has(status, "verdict: green"));
    CHECK(has(status, "waits for an approval or a timer: deploy"));
    // Nothing ran at all: that is no green.
    auto v = boost::json::parse(c.json());
    v.at("data")
        .at("repository")
        .at("pullRequest")
        .at("commits")
        .at("nodes")
        .as_array()
        .back()
        .at("commit")
        .at("statusCheckRollup")
        .at("contexts")
        .at("nodes") = boost::json::array{deploy};
    CHECK(has(Seen(boost::json::serialize(v)).status(), "verdict: pending"));
}

TEST_CASE("a bot that says its review is on the way is waited for", "[tools][forge]") {
    const ReviewCase first{.here = {}, .merged = {}, .check = {}};
    const auto soon = words("<h3>Looking for bugs?</h3>\nCheck back in a few minutes.");
    Seen s(with_words(first, {}, {soon}));
    CHECK(has(s.status(), "it says that its review is on the way"));
    s.at(kLater);
    CHECK(has(s.status(), "verdict: unreviewed"));
}

TEST_CASE("a review GitHub requires may still come from the bot", "[tools][forge]") {
    auto v = boost::json::parse(
        ReviewCase{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}}.json());
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    pr["reviewDecision"] = "REVIEW_REQUIRED";
    pr["mergeStateStatus"] = "BLOCKED";
    Seen s(boost::json::serialize(v));
    CHECK(has(s.status(), "verdict: pending"));
    s.at(kLater);
    CHECK(has(s.status(), "verdict: unmergeable"));
}

TEST_CASE("a bot that only approves is not waited for", "[tools][forge]") {
    const boost::json::array usual{bot_review("feed", 0)};
    const auto asked = with_words({.here = {}, .merged = {usual, usual}, .check = {}}, {}, {});
    const auto with = [&asked](const std::string& last) {
        Seen s(asked);
        s.f.gh.on_json({"api", "graphql", "number=7"}, last);
        return s.status();
    };
    CHECK(has(with(last_pr("reviews", words(""))), "verdict: green"));
    CHECK(has(with(last_pr("reviews", words("Automatically approved"))), "verdict: green"));
    CHECK(has(with(last_pr("reviews", words(long_review()))), "verdict: pending"));
    auto on_lines = words("");
    on_lines["comments"] = boost::json::object{
        {"nodes", boost::json::array{boost::json::object{{"replyTo", nullptr}}}}};
    CHECK(has(with(last_pr("reviews", on_lines)), "verdict: pending"));
    CHECK(has(with(last_pr("reviews", reply(words("")))), "verdict: green"));
}

TEST_CASE("a bot whose check passed was there", "[tools][forge]") {
    const ReviewCase passed{.here = {bot_review(kOldHead), bot_review(kOldHead, 1, "other")},
                            .merged = {},
                            .check = bot_check("SUCCESS")};
    Seen s(passed.json(), kLater); // `other` did not come
    s.f.gh.on_json({"api", "graphql", "number=12"},
                   ReviewCase{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}}.json());
    CHECK(has(s.status(), "verdict: unreviewed"));
    s.at("2026-12-14T10:05:00Z");
    CHECK(has(s.status(), "verdict: pending"));
}

TEST_CASE("a bot without a check is waited for until its first review of the PR",
          "[tools][forge]") {
    const boost::json::array usual{bot_review("feed", 0)}; // at any commit, not the merged head
    const ReviewCase missing{.here = {}, .merged = {usual, usual, {}}, .check = {}};
    Seen waiting(with_words(missing, {}, {}));
    waiting.f.gh.on_json({"api", "graphql", "number=7"}, last_pr("reviews", words(long_review())));
    const auto s = waiting.status();
    CHECK(has(s, "verdict: pending"));
    CHECK(has(s, "2 of the last 3 merged PRs"));
    auto once = missing;
    once.here = {bot_review(kOldHead, 0)};
    CHECK(has(status_of(once), "verdict: green"));
}

TEST_CASE("a bot's commit status is its check", "[tools][forge]") {
    auto review = bot_review(kOldHead, 0);
    review.at("commit").as_object()["status"] =
        boost::json::object{{"contexts",
                             boost::json::array{boost::json::object{
                                 {"creator", {{"__typename", "Bot"}, {"login", "revue"}}}}}}};
    ReviewCase c{.here = {review}, .merged = {}, .check = {}};
    CHECK(has(status_of(c), "verdict: pending")); // it comes back for every head
    c.check = boost::json::object{{"__typename", "StatusContext"},
                                  {"context", "revue"},
                                  {"state", "SUCCESS"},
                                  {"createdAt", "2026-12-14T10:04:00Z"},
                                  {"creator", {{"__typename", "Bot"}, {"login", "revue"}}}};
    CHECK(has(status_of(c), "verdict: green"));
}

TEST_CASE("a bot that only comments is expected when its comments are reviews", "[tools][forge]") {
    const ReviewCase none{.here = {}, .merged = {{}, {}, {}}, .check = {}};
    const auto said = [](std::string_view body) {
        return boost::json::serialize(boost::json::object{
            {"data",
             {{"repository",
               {{"pullRequest", {{"comments", {{"nodes", boost::json::array{words(body)}}}}}}}}}}});
    };
    const auto asked = with_words(none, {}, {}, {words("")});
    Seen review(asked);
    review.f.gh.on_json({"api", "graphql", "number=7"}, said("<h3>Code Review by Revue</h3>"));
    CHECK(has(review.status(), "verdict: pending"));
    Seen coverage(asked);
    coverage.f.gh.on_json({"api", "graphql", "number=7"}, said("## Coverage 81 %"));
    CHECK(has(coverage.status(), "verdict: green"));
    Seen there(with_words(none, {}, {words("<h3>Code Review by Revue</h3>")}, {words("")}));
    CHECK(has(there.status(), "verdict: green"));
    Seen paused(with_words(none, {}, {words("Revue reviews are paused: trial over")}, {words("")}));
    CHECK(has(paused.status(), "verdict: unreviewed"));
}

TEST_CASE("a bot that let one head pass is not waited for again, unless it shows up",
          "[tools][forge]") {
    ReviewCase c{.here = {bot_review(kOldHead)}, .merged = {}, .check = {}};
    const auto missing = c.json();
    c.here = {bot_review(kHead)};
    Seen s(missing, kLater); // one answer per call below, in this order
    s.f.gh.on_json({"api", "graphql", "number=12"}, missing);
    s.f.gh.on_json({"api", "graphql", "number=12"}, c.json());
    s.f.gh.on_json({"api", "graphql", "number=12"}, missing);
    CHECK(has(s.status(), "verdict: unreviewed"));
    s.at("2026-12-14T10:05:00Z"); // as after a push: its 15 minutes have only begun
    CHECK(has(s.status(), "it did not come for an earlier head either"));
    CHECK(has(s.status(), "verdict: green"));
    CHECK(has(s.status(), "verdict: pending"));
}

TEST_CASE("from the third round on only what breaks normal use is fixed", "[tools][forge]") {
    ReviewCase c{.here = {bot_review(kHead)}, .merged = {}, .check = {}};
    const auto threads = [&c](boost::json::array reviews) {
        auto v = boost::json::parse(c.json());
        auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
        pr["reviews"] = boost::json::object{{"nodes", std::move(reviews)}};
        pr["reviewThreads"] = boost::json::object{
            {"nodes", boost::json::array{boost::json::object{{"isResolved", false}}}}};
        return Seen(boost::json::serialize(v)).status();
    };
    CHECK_FALSE(has(threads({bot_review("one"), bot_review("one")}), "breaks normal use"));
    const auto third = threads({bot_review("one"), bot_review("two")});
    CHECK(has(third, "verdict: threads"));
    CHECK(has(third, "3 heads were reviewed already: fix only what breaks normal use"));
}

TEST_CASE("pr threads also shows what was said outside threads", "[tools][forge]") {
    auto v = boost::json::parse(gh_fixture("threads_page2.json"));
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    auto review = words("<!-- x --><h3>Summary</h3>\n<details>\n1. `a.cpp:3` leaks</details>");
    review["state"] = "COMMENTED";
    review["commit"] = boost::json::object{{"oid", kHead}};
    auto own = words("mine", "dev");
    own.at("author").at("__typename") = "User";
    own["viewerDidAuthor"] = true;
    auto before = review;
    before["body"] = "an earlier summary";
    pr["reviews"] =
        boost::json::object{{"nodes", boost::json::array{before, review, reply(review_words(""))}}};
    pr["comments"] = boost::json::object{
        {"nodes", boost::json::array{own, words(std::string(5000, 'y'), "greta")}}};
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
    const auto s = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}}).content;
    CAPTURE(s);
    CHECK(has(s, "revue (review, COMMENTED, of a1b2c3d): Summary\n\n1. `a.cpp:3` leaks"));
    CHECK(has(s, "greta (comment): yyy"));
    CHECK(has(s, "[… 1000 more bytes: all: true]"));
    CHECK_FALSE(has(s, "an earlier summary"));
    const auto whole =
        f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}, {"all", true}}).content;
    CHECK_FALSE(has(whole, "more bytes"));
    CHECK_FALSE(has(s, "mine"));
}

// ---- red that is not the change's fault ----------------------------------------------------

TEST_CASE("blame: what a failed job's log says about whose fault it is", "[tools][forge]") {
    using enum forge::Blame;
    const auto of = [&](std::string_view log) { return forge::blame(log, {"src/net/parser.cpp"}); };
    CHECK(of("src/net/parser.cpp:3: error: no member\n") == change);
    CHECK(of("FAILED: parser_test: wrong token\n") == change); // its test
    CHECK(of("all good\n") == change);                         // nothing to go by
    CHECK(of("tests/clock_test.cpp:9: FAILED: too slow\n") == unrelated);
    CHECK(of("FAILED: parsers of another kind\n") == unrelated);
    CHECK(forge::blame("FAILED: clock\n", {}) == change);         // the files are not known
    CHECK(forge::blame("FAILED: clock\n", {"a/ab.c"}) == change); // a name too short to look for
    CHECK(forge::blame("FAILED: clock\n", {"web/pnpm-lock.yaml"}) == change);
    CHECK(forge::blame("Could not resolve host: x\n", {"web/pnpm-lock.yaml"}) == infrastructure);
    // As Docker Hub refuses a pull, with the runner's own last word under it.
    CHECK(of("2026-12-16T10:00:00.1234567Z Error response from daemon: toomanyrequests: You have "
             "reached your unauthenticated pull rate limit.\n"
             "2026-12-16T10:00:01.1234567Z ##[error]Docker pull failed with exit code 1\n"
             "2026-12-16T10:00:01.1234567Z ##[error]Process completed with exit code 1.\n") ==
          infrastructure);
    CHECK(of("parser.cpp: warning\nfatal: unable to access: Could not resolve host: x\n") ==
          infrastructure);
    // The file is named near the error, not in it: rustc, jest, eslint, ruff.
    CHECK(of("error[E0425]: cannot find value `x`\n --> src/net/parser.cpp:3:5\n") == change);
    CHECK(of("src/net/parser.cpp\n  3:5  error  'x' is not defined  no-undef\n") == change);
    CHECK(of("src/net/parser.cpp:3:1: F401 unused import\nFound 1 error.\n") == change);
    CHECK(of("FAILED: clock\n" + std::string(30, '\n') + "parser_test passed\n") == unrelated);
    std::string jest = "FAIL src/parser.test.ts\n";
    for (int i = 0; i < 14; ++i) {
        jest += "PASS src/other.test.ts\n";
    }
    CHECK(of(jest + "Tests: 1 failed, 14 passed\n") == change);
    CHECK(of("Diff in /home/runner/work/x/src/net/parser.cpp:903:\n+  a\n") == change);
    CHECK(of("go: downloading github.com/pkg/errors\n" + std::string(30, '\n') +
             "--- FAIL: TestX\n    parser_test.go:12: got 1\n") == change);
    // A server the tests start themselves is no outage.
    CHECK(of("Error: connection reset by peer 127.0.0.1:5432\n") == unrelated);
    CHECK(of("Error: connect ECONNREFUSED: connection refused\n") == unrelated);
    // A retry that worked is not what it died of.
    CHECK(of("curl: connection reset by peer, retrying\nparser.cpp:3: error: no member\n") ==
          change);
}

namespace {

// status_failing.json whose PR changes `path`, with the failed job re-run as `job`. The recorded
// run still has a job going; without `busy` that one is over.
std::string red(std::string_view path, int job = 102, bool busy = false) {
    auto v = boost::json::parse(gh_fixture("status_failing.json"));
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    pr["files"] =
        boost::json::object{{"nodes", boost::json::array{boost::json::object{{"path", path}}}}};
    for (auto& c : pr.at("commits")
                       .at("nodes")
                       .as_array()
                       .back()
                       .at("commit")
                       .at("statusCheckRollup")
                       .at("contexts")
                       .at("nodes")
                       .as_array()) {
        auto& check = c.as_object();
        if (check.at("name").as_string() == "test") {
            check["databaseId"] = job;
        } else if (!busy) {
            check["status"] = "COMPLETED";
            check["conclusion"] = "SUCCESS";
        }
    }
    return boost::json::serialize(v);
}

} // namespace

TEST_CASE("a failure that names the change is never re-run", "[tools][forge]") {
    Seen s(red("tests/x_test.cpp")); // job_log.txt: tests/x_test.cpp:12: FAILED
    s.f.gh.on({"actions/jobs/102/logs"},
              {.exit_code = 0, .out = gh_fixture("job_log.txt"), .err = {}});
    CHECK(has(s.status(), "verdict: failing"));
    CHECK(s.f.gh.count("run rerun") == 0);
    Seen unread(red("src/other.cpp")); // nor one whose log cannot be read
    unread.f.gh.on({"actions/jobs/102/logs"}, {.exit_code = 1, .out = "", .err = "HTTP 410"});
    CHECK(has(unread.status(), "verdict: failing"));
    CHECK(unread.f.gh.count("run rerun") == 0);
}

TEST_CASE("a coloured log is read, and names the change too", "[tools][forge]") {
    const auto status_for = [](std::string_view changed) {
        Seen s(red(changed)); // as jest prints it
        s.f.gh.on({"actions/jobs/102/logs"},
                  {.exit_code = 0,
                   .out = "\x1b[1m\x1b[31mFAIL\x1b[39m \x1b[2msrc/\x1b[22m\x1b[1mparser.test.ts\n",
                   .err = {}});
        s.f.gh.on({"run", "rerun", "9001", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
        return s.status();
    };
    CHECK_FALSE(has(status_for("src/parser.ts"), "re-ran"));
    CHECK(has(status_for("src/other.ts"), "re-ran the failed jobs once"));
}

TEST_CASE("a failure elsewhere is re-run once, and red again it is real", "[tools][forge]") {
    Seen s(red("src/other.cpp"));
    s.f.gh.on_json({"api", "graphql", "number=12"}, red("src/other.cpp"));
    s.f.gh.on_json({"api", "graphql", "number=12"}, red("src/other.cpp", 202));
    s.f.gh.on({"actions/jobs/102/logs"},
              {.exit_code = 0, .out = gh_fixture("job_log.txt"), .err = {}});
    s.f.gh.on({"run", "rerun", "9001", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
    CHECK(has(s.status(), "may be a flaky test"));
    CHECK(has(s.status(), "still to come"));
    CHECK(has(s.status(), "red again"));
    CHECK(s.f.gh.count("run rerun 9001 --failed") == 1);
}

TEST_CASE("a re-run waits until the rest of the workflow run is over", "[tools][forge]") {
    Seen s(red("src/other.cpp", 102, true));
    s.f.gh.on_json({"api", "graphql", "number=12"}, red("src/other.cpp"));
    s.f.gh.on({"actions/jobs/102/logs"},
              {.exit_code = 0, .out = gh_fixture("job_log.txt"), .err = {}});
    s.f.gh.on({"run", "rerun", "9001", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
    CHECK(has(s.status(), "will be re-run once when the rest of their run is over"));
    CHECK(s.f.gh.count("run rerun") == 0);
    CHECK(has(s.status(), "re-ran the failed jobs once"));
}

TEST_CASE("a re-run does not wait for a job that may never end", "[tools][forge]") {
    const auto log = [](Seen& s) {
        s.f.gh.on({"actions/jobs/102/logs"},
                  {.exit_code = 0, .out = gh_fixture("job_log.txt"), .err = {}});
    };
    Seen hours(red("src/other.cpp", 102, true));
    log(hours);
    CHECK(has(hours.status(), "will be re-run once"));
    CHECK(has(hours.status(), "will be re-run once"));
    CHECK(hours.f.gh.count("actions/jobs/102/logs") == 1); // a log never changes
    hours.at("2026-12-14T12:10:00Z");
    CHECK(has(hours.status(), "not re-run"));
    auto v = red("src/other.cpp", 102, true);
    v.replace(v.find("IN_PROGRESS"), 11, "WAITING"); // for an approval
    Seen approval(v);
    log(approval);
    CHECK(has(approval.status(), "not re-run"));
    CHECK(approval.f.gh.count("run rerun") == 0);
}

TEST_CASE("what was red first is named once it is green on the same commit", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    REQUIRE(f.gh.state().claim_rerun(9001, "test", {}));
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CHECK(has(s, "verdict: green"));
    CHECK(has(s, "red first, then green on the same commit: test"));
}
