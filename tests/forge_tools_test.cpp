#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/forge/ci_logs.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/gh.hpp"
#include "lol/tools/forge/receipt.hpp"
#include "lol/tools/forge/reply.hpp"
#include "lol/tools/forge/review_text.hpp"
#include "lol/tools/forge/threads.hpp"

#include "support/der_key.hpp"
#include "support/fake_key.hpp"
#include "support/process_state.hpp"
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
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::test::FakeGhRunner;
using lol::test::gh_fixture;
using lol::test::ToolHarness;
namespace forge = lol::tools::forge;

namespace {

// The PR conversation of a threads response with nothing said: one page, read whole.
boost::json::object no_conversation() {
    return {{"pageInfo", {{"hasNextPage", false}, {"endCursor", nullptr}}},
            {"nodes", boost::json::array{}}};
}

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
        {"data",
         {{"repository",
           {{"pullRequest", {{"reviewThreads", rt}, {"comments", no_conversation()}}}}}}}});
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
    f.gh.on_json({"api", "graphql", "number=12"}, green_with("headRefName", "feat/x"));
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on({"-X DELETE repos/{owner}/{repo}/git/refs/heads/feat/x"},
            {.exit_code = 0, .out = "", .err = {}});
    f.gh.on({"repos/{owner}/{repo}/git/ref/heads/feat/x"},
            {.exit_code = 0, .out = "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678\n", .err = {}});
    f.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    REQUIRE_FALSE(f.h.call(forge::pr_tool(), {{"pr", 12}}).is_error);
    const auto r =
        f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}, {"method", "rebase"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(f.gh.count("pr merge 12 --rebase --match-head-commit "
                     "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678") == 1);
    CHECK(f.gh.count("--admin") == 0); // a merge GitHub allows needs no admin
    CHECK(has(r.content, "merge sha 0123456789abcdef0123456789abcdef01234567"));
    CHECK(f.gh.count("api graphql") == 2); // pr_status, then pr_merge's own check right before
    CHECK(f.gh.count("compare/main...a1b2c3d4e5f60718293a4b5c6d7e8f9012345678 --jq .behind_by") ==
          1); // built on the base's tip
    CHECK(has(r.content, "branch deleted"));
    // The remote branch goes in a call of its own: `gh pr merge --delete-branch` would also
    // switch the user's checkout and delete the local branch.
    CHECK(f.gh.count("--delete-branch") == 0);
    CHECK(f.gh.count("api -X DELETE repos/{owner}/{repo}/git/refs/heads/feat/x") == 1);
}

TEST_CASE("pr_write merge: merged on GitHub at the same head is merged, whatever gh said after",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, green_with("headRefName", "feat/x"));
    f.gh.on_json({"viewerPermission"},
                 R"({"data":{"repository":{"nameWithOwner":"o/r","defaultBranchRef":)"
                 R"({"name":"main"},"viewerPermission":"ADMIN"}}})");
    f.gh.on({"--admin"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on({"pr merge 12"},
            {.exit_code = 1,
             .out = "",
             .err = "failed to run git: fatal: 'main' is already used by worktree at '/w'"});
    f.gh.on_json({"pr", "view", "12"},
                 R"({"state":"MERGED","headRefOid":"a1b2c3d4e5f60718293a4b5c6d7e8f9012345678",)"
                 R"("mergeCommit":{"oid":"0123456789abcdef"},"url":"u"})");
    // GitHub deleted it already (the repository's auto-delete): that is deleted too.
    f.gh.on({"git/ref/heads/feat/x"},
            {.exit_code = 1, .out = "", .err = "gh: Not Found (HTTP 404)"});
    f.gh.on({"-X DELETE"},
            {.exit_code = 1, .out = "", .err = "gh: Reference does not exist (HTTP 422)"});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "PR #12 merged: merge sha 0123456789abcdef"));
    CHECK(has(r.content, "already used by worktree")); // told, as a note
    CHECK(has(r.content, "branch deleted"));
    CHECK(f.gh.count("--admin") == 0);
    CHECK(f.gh.count("pr merge") == 1);

    // A branch GitHub would not delete is kept, and said so; the merge still stands.
    ForgeHarness g;
    g.gh.on_json({"api", "graphql", "number=12"}, green_with("headRefName", "feat/x"));
    g.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    g.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    g.gh.on({"git/ref/heads/feat/x"},
            {.exit_code = 0, .out = "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678\n", .err = {}});
    g.gh.on({"-X DELETE"}, {.exit_code = 1, .out = "", .err = "HTTP 403: protected branch"});
    const auto kept = g.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    REQUIRE_FALSE(kept.is_error);
    CHECK(has(kept.content, "PR #12 merged"));
    CHECK(has(kept.content, "branch kept: "));
    CHECK(has(kept.content, "protected branch"));
}

TEST_CASE("pr_write merge keeps a head branch pushed to after the merge", "[tools][forge]") {
    // A collaborator's commit landed on the branch between the merge and the cleanup: deleting
    // the branch would lose it, since the PR merged only the head before it.
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, green_with("headRefName", "feat/x"));
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    f.gh.on({"git/ref/heads/feat/x"},
            {.exit_code = 0, .out = "ffffffffffffffffffffffffffffffffffffffff\n", .err = {}});
    f.gh.on({"-X DELETE"}, {.exit_code = 0, .out = "", .err = {}});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "PR #12 merged"));
    CHECK(has(r.content, "branch kept: feat/x moved to ffffffffffff"));
    CHECK(f.gh.count("-X DELETE") == 0);
    // Unreadable: no proof it is still the merged head, so it stays.
    ForgeHarness g;
    g.gh.on_json({"api", "graphql", "number=12"}, green_with("headRefName", "feat/x"));
    g.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    g.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    g.gh.on({"git/ref/heads/feat/x"}, {.exit_code = 1, .out = "", .err = "HTTP 502"});
    const auto unread = g.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(has(unread.content, "branch kept: "));
    CHECK(g.gh.count("-X DELETE") == 0);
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
    CHECK(has(r.content, "pr {action: \"wait\", pr: 12}, then merge again"));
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
    // A queue sets the method and deletes the branch itself; gh refuses both flags there.
    f.gh.on({"pr merge 12", "--squash"},
            {.exit_code = 1, .out = "", .err = "the merge strategy for main is set by the queue"});
    f.gh.on({"pr merge 12", "--delete-branch"},
            {.exit_code = 1, .out = "", .err = "cannot delete the branch of a queued PR"});
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr", "view", "12"}, R"({"state":"OPEN","mergeCommit":null,"url":"u"})");
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(f.gh.count("compare/") == 0);
    CHECK(f.gh.count("pr merge 12 --match-head-commit a1b2c3d4e5f60718293a4b5c6d7e8f9012345678") ==
          1);
    CHECK(f.gh.count("--squash") == 0);
    CHECK(f.gh.count("--delete-branch") == 0);
    CHECK(f.gh.count("--admin") == 0); // an admin merge would jump the queue
    CHECK(f.gh.count("git/refs") == 0);
    CHECK(has(r.content, "queued to merge"));
    CHECK(has(r.content, "next: pr {action: \"wait\", pr: 12}")); // not the checkout's own PR
}

TEST_CASE("pr: a PR in the merge queue is waited for, and a drop says why", "[tools][forge]") {
    const auto status =
        [](std::initializer_list<std::pair<std::string_view, boost::json::value>> fields) {
            auto v = boost::json::parse(gh_fixture("status_green.json"));
            auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
            pr["isMergeQueueEnabled"] = true;
            for (const auto& [key, value] : fields) {
                pr[key] = value;
            }
            return boost::json::serialize(v);
        };
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"},
                 status({{"isInMergeQueue", true},
                         {"mergeQueueEntry",
                          {{"position", 2},
                           {"state", "AWAITING_CHECKS"},
                           {"enqueuedAt", "2026-12-14T10:00:00Z"}}}}));
    const auto queued = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CHECK(has(queued, "verdict: pending — in the merge queue (position 2, awaiting_checks)"));
    f.gh.state().now = [] { return *forge::parse_time("2026-12-14T12:30:00Z"); };
    CHECK(has(f.h.call(forge::pr_tool(), {{"pr", 12}}).content,
              "verdict: stalled — in the merge queue for more than 2 h"));

    // Dropped (as GitHub records it: the queue's own commit has the base and the head as parents).
    const auto dropped = [&status](std::vector<std::string_view> parents) {
        boost::json::array nodes;
        for (const auto oid : parents) {
            nodes.push_back(boost::json::object{{"oid", oid}});
        }
        const boost::json::object check{{"name", "test (linux)"},
                                        {"conclusion", "FAILURE"},
                                        {"checkSuite", {{"workflowRun", {{"databaseId", 777}}}}}};
        const boost::json::object drop{
            {"reason", "failed_checks"},
            {"createdAt", "2026-12-14T10:04:00Z"},
            {"beforeCommit",
             {{"parents", {{"nodes", nodes}}},
              {"statusCheckRollup", {{"contexts", {{"nodes", boost::json::array{check}}}}}}}}};
        ForgeHarness g;
        g.gh.on_json({"api", "graphql", "number=12"},
                     status({{"isInMergeQueue", false},
                             {"queueDrops", {{"nodes", boost::json::array{drop}}}}}));
        return g.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    };
    const auto said = dropped({"base", kGreenHead});
    CAPTURE(said);
    CHECK(has(said, "verdict: green")); // its own checks passed: it may be queued again
    CHECK(has(said,
              "the merge queue dropped this head (failed_checks: test (linux); pr {action: "
              "\"logs\", run: 777})"));
    // An earlier head: the new one starts afresh.
    CHECK_FALSE(has(dropped({"base", "0123"}), "dropped"));
    // A queue that squashes tests a commit with the base alone as parent: no word on which head.
    const auto unnamed = dropped({"base"});
    CAPTURE(unnamed);
    CHECK_FALSE(has(unnamed, "dropped this head"));
    CHECK(has(unnamed,
              "the merge queue dropped this PR at 2026-12-14 10:04 UTC (failed_checks: test "
              "(linux); pr {action: \"logs\", run: 777}), and GitHub does not say at which head"));
}

TEST_CASE("pr_write merge brings a PR up to date that a rule holds for being behind",
          "[tools][forge]") {
    // Every check passed, no thread, and main requires the head to be up to date: the update is
    // all that is left, so the merge does it instead of naming a command for it.
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, green_with("mergeStateStatus", "BEHIND"));
    f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "2\n", .err = {}});
    f.gh.on({"pr update-branch 12"}, {.exit_code = 0, .out = "", .err = {}});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(f.gh.count("pr update-branch 12") == 1);
    CHECK(f.gh.count("pr merge") == 0);
    CHECK(has(r.content, "Updated the branch"));
    CHECK(has(r.content, "pr {action: \"wait\", pr: 12}"));
}

TEST_CASE("pr_write merge of a merged PR is done, not refused", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, green_with("state", "MERGED"));
    f.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.starts_with("PR #12 merged: merge sha 0123456789abcdef"));
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE("pr_write merge takes a method the repository allows", "[tools][forge]") {
    const auto repo = [](ForgeHarness& f) {
        f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
        f.gh.on_json({"mergeCommitAllowed"},
                     R"({"data":{"repository":{"nameWithOwner":"o/r","defaultBranchRef":)"
                     R"({"name":"main"},"viewerPermission":"WRITE","squashMergeAllowed":false,)"
                     R"("mergeCommitAllowed":false,"rebaseMergeAllowed":true}}})");
        f.gh.on({"pr merge 12 --squash"},
                {.exit_code = 1,
                 .out = "",
                 .err = "GraphQL: Squash merges are not allowed on this repository. "
                        "(mergePullRequest)"});
        f.gh.on({"pr merge 12 --rebase"}, {.exit_code = 0, .out = "", .err = {}});
        f.gh.on_json({"pr", "view", "12", "state"}, R"({"state":"OPEN","headRefOid":"x"})");
        f.gh.on_json({"pr", "view", "12", "state"}, gh_fixture("pr_view_merged.json"));
    };
    ForgeHarness f;
    repo(f);
    f.gh.reset({"pr", "view", "12", "state"},
               {.exit_code = 0, .out = gh_fixture("pr_view_merged.json"), .err = {}});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "via rebase)"));
    CHECK(f.gh.count("--admin") == 0);
    // Asked for by name: never swapped behind the caller's back, but told what works.
    ForgeHarness g;
    repo(g);
    const auto named =
        g.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}, {"method", "squash"}});
    CHECK(named.is_error);
    CHECK(has(named.content, "This repository allows rebase: merge again with that `method`"));
    CHECK_FALSE(has(named.content, "needs admin"));
    CHECK(g.gh.count("pr merge") == 1);
}

TEST_CASE("pr_write merge looks again before the attempt with another method", "[tools][forge]") {
    // Squash is refused, and meanwhile something moved: rebase must not go by the old look.
    const auto refused = [](ForgeHarness& f) {
        f.gh.on_json({"mergeCommitAllowed"},
                     R"({"data":{"repository":{"nameWithOwner":"o/r","defaultBranchRef":)"
                     R"({"name":"main"},"viewerPermission":"ADMIN","squashMergeAllowed":false,)"
                     R"("mergeCommitAllowed":false,"rebaseMergeAllowed":true}}})");
        f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
        f.gh.on({"pr merge 12 --squash"},
                {.exit_code = 1,
                 .out = "",
                 .err = "GraphQL: Squash merges are not allowed on this repository."});
        f.gh.on({"pr merge 12 --rebase"}, {.exit_code = 0, .out = "", .err = {}});
        f.gh.on({"pr update-branch 12"}, {.exit_code = 0, .out = "", .err = {}});
        f.gh.on_json({"pr", "view", "12"}, R"({"state":"OPEN","headRefOid":"x"})");
    };
    const auto merge = [](ForgeHarness& f) {
        const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(f.gh.count("pr merge 12 --squash") == 1);
        CHECK(f.gh.count("pr merge 12 --rebase") == 0);
        return r.content;
    };
    ForgeHarness check; // a check started, or failed, on the same head
    refused(check);
    check.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_failing.json"));
    const auto red = merge(check);
    CHECK(has(red, "verdict: failing"));
    CHECK(has(red, "Squash merges are not allowed"));

    ForgeHarness base; // the base moved
    refused(base);
    base.gh.on({"compare/main..."}, {.exit_code = 0, .out = "2\n", .err = {}});
    CHECK(has(merge(base), "main has 2 commit(s) that head a1b2c3d4e lacks"));
    CHECK(base.gh.count("pr update-branch 12") == 1);

    ForgeHarness head; // somebody pushed, and that is green too
    refused(head);
    head.gh.on_json({"api", "graphql", "number=12"}, green_with("headRefOid", "ffffffffffff"));
    CHECK(has(merge(head), "the head moved from a1b2c3d4e to fffffffff"));

    ForgeHarness queue; // a merge queue is there now: the next attempt is the queue's
    refused(queue);
    queue.gh.on_json({"api", "graphql", "number=12"}, green_with("isMergeQueueEnabled", true));
    queue.gh.on({"pr merge 12 --match-head-commit"}, {.exit_code = 0, .out = "", .err = {}});
    const auto handed = queue.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(handed.content);
    CHECK_FALSE(handed.is_error);
    CHECK(has(handed.content, "queued to merge"));
    CHECK(has(handed.content, "via the merge queue"));
    CHECK(queue.gh.count("pr merge 12 --rebase") == 0);

    ForgeHarness word; // somebody asked for something
    refused(word);
    auto asked = boost::json::parse(gh_fixture("status_green.json"));
    asked.at("data").at("repository").at("pullRequest").as_object()["comments"] =
        boost::json::object{{"nodes",
                             boost::json::array{boost::json::object{
                                 {"id", "IC_7"},
                                 {"author", {{"__typename", "User"}, {"login", "ann"}}},
                                 {"authorAssociation", "MEMBER"},
                                 {"body", "Wait, rename the flag first."}}}}};
    word.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(asked));
    CHECK(has(merge(word), "- IC_7 ann: Wait, rename the flag first."));
}

TEST_CASE("pr_write merge never jumps a merge queue as an admin", "[tools][forge]") {
    ForgeHarness f;
    const auto queued = green_with("isMergeQueueEnabled", true);
    f.gh.on_json({"api", "graphql", "number=12"}, queued);
    f.gh.on_json({"viewerPermission"},
                 R"({"data":{"repository":{"nameWithOwner":"o/r","defaultBranchRef":)"
                 R"({"name":"main"},"viewerPermission":"ADMIN"}}})");
    f.gh.on({"--admin"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on({"pr merge 12"},
            {.exit_code = 1, .out = "", .err = "GraphQL: Base branch policy prohibits the merge."});
    f.gh.on_json({"pr", "view", "12"}, R"({"state":"OPEN","mergeCommit":null,"url":"u"})");
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(f.gh.count("--admin") == 0);
    CHECK(has(r.content, "Base branch policy prohibits the merge"));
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
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "head branch was modified"));
    CHECK(has(r.content, "verdict: failing"));
    CHECK(f.gh.count("--admin") == 0); // never past a red check
    CHECK(f.gh.count("viewerPermission") == 0);
}

namespace {

// What main requires: a ruleset's required check and a classic protection's, both passed by
// status_green.json's checks unless `extra` names one it lacks.
void require_checks(lol::test::FakeGhRunner& gh, std::string_view extra = {}) {
    gh.on_json(
        {"api", "repos/{owner}/{repo}/rules/branches/main"},
        std::format(R"([{{"type":"pull_request"}},{{"type":"required_status_checks",)"
                    R"("parameters":{{"required_status_checks":[{{"context":"build"}}{}]}}}}])",
                    extra.empty() ? std::string() : std::format(R"(,{{"context":"{}"}})", extra)));
    gh.on_json({"api", "repos/{owner}/{repo}/branches/main"},
               R"({"name":"main","protection":{"required_status_checks":{"contexts":["test"]}}})");
}

// A green PR whose merge GitHub refuses for a rule (a required review), merged with this
// permission; `fresh` is the status read after the refusal.
struct RuleMerge {
    ForgeHarness f;

    explicit RuleMerge(std::string_view permission, const std::string& fresh = {}) {
        require_checks(f.gh);
        const auto blocked = green_with("reviewDecision", "REVIEW_REQUIRED");
        f.gh.on_json({"api", "graphql", "number=12"}, blocked);
        f.gh.on_json({"api", "graphql", "number=12"}, fresh.empty() ? blocked : fresh);
        f.gh.on_json(
            {"viewerPermission"},
            std::format(R"({{"data":{{"repository":{{"nameWithOwner":"o/r","defaultBranchRef":)"
                        R"({{"name":"main"}},"viewerPermission":"{}"}}}}}})",
                        permission));
        f.gh.on({"--admin"}, {.exit_code = 0, .out = "", .err = {}});
        f.gh.on({"pr merge 12"},
                {.exit_code = 1,
                 .out = "",
                 .err = "GraphQL: Base branch policy prohibits the merge. (mergePullRequest)"});
        f.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    }

    lol::tools::ToolResult merge() {
        return f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    }
};

} // namespace

TEST_CASE("pr_write merge goes past a branch rule as an admin, and only then", "[tools][forge]") {
    RuleMerge admin("ADMIN");
    const auto r = admin.merge();
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "PR #12 merged (admin: a required review (REVIEW_REQUIRED)): merge sha"));
    CHECK(admin.f.gh.count("pr merge 12 --squash --match-head-commit "
                           "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678") == 2); // normal first
    CHECK(admin.f.gh.count("--match-head-commit a1b2c3d4e5f60718293a4b5c6d7e8f9012345678 "
                           "--admin") == 1);

    RuleMerge writer("WRITE");
    const auto refused = writer.merge();
    CHECK(refused.is_error);
    CHECK(has(refused.content,
              "blocked: needs admin: GitHub still holds a required review "
              "(REVIEW_REQUIRED) against a green head (the gh login is WRITE, "
              "not ADMIN)"));
    CHECK(writer.f.gh.count("--admin") == 0);
}

TEST_CASE("pr_write merge goes past no rule on a head the base moved past", "[tools][forge]") {
    // Up to date before the normal merge, which a rule refuses; behind by the admin's turn.
    RuleMerge admin("ADMIN");
    admin.f.gh.reset({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
    admin.f.gh.on({"compare/main..."}, {.exit_code = 0, .out = "1\n", .err = {}});
    admin.f.gh.on({"pr update-branch 12"}, {.exit_code = 0, .out = "", .err = {}});
    const auto r = admin.merge();
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(admin.f.gh.count("compare/main...") == 2);
    CHECK(admin.f.gh.count("pr merge 12 --squash") == 1); // the normal one was tried
    CHECK(has(r.content, "Base branch policy prohibits the merge"));
    CHECK(admin.f.gh.count("--admin") == 0);
    CHECK(admin.f.gh.count("pr update-branch 12") == 1);
    CHECK(has(r.content, "main has 1 commit(s)"));
}

TEST_CASE("pr_write merge goes past no rule on a base that got a merge queue", "[tools][forge]") {
    auto queue = boost::json::parse(green_with("reviewDecision", "REVIEW_REQUIRED"));
    queue.at("data").at("repository").at("pullRequest").as_object()["isMergeQueueEnabled"] = true;
    RuleMerge admin("ADMIN", boost::json::serialize(queue));
    const auto r = admin.merge();
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(admin.f.gh.count("pr merge 12 --squash") == 1);
    CHECK(admin.f.gh.count("pr merge") == 1);
    CHECK(admin.f.gh.count("--admin") == 0);
    CHECK(has(r.content, "main has a merge queue now: merge again to hand the PR to it"));
}

TEST_CASE("pr_write merge says who merges when the login may not", "[tools][forge]") {
    RuleMerge reader("READ");
    const auto r = reader.merge();
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(has(r.content, "blocked: the gh login may not merge here (READ on o/r)"));
    CHECK(has(r.content, "report that a maintainer has to merge it"));
    CHECK(reader.f.gh.count("--admin") == 0);
}

TEST_CASE("pr_write merge never takes a missing required check for a rule to go past",
          "[tools][forge]") {
    // GitHub blocks the head because the required "deploy" never registered on it.
    ForgeHarness f;
    require_checks(f.gh, "deploy");
    f.gh.on_json({"api", "graphql", "number=12"}, green_with("mergeStateStatus", "BLOCKED"));
    f.gh.on({"--admin"}, {.exit_code = 0, .out = "", .err = {}});
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(has(r.content, "required check(s) not reported on this head yet: deploy"));
    CHECK(f.gh.count("pr merge 12") == 0);
    CHECK(f.gh.count("--admin") == 0);

    // Requirements that cannot be read: no verdict, so no merge either.
    ForgeHarness g;
    g.gh.on({"api", "repos/{owner}/{repo}/rules/branches/main"},
            {.exit_code = 1, .out = "", .err = "HTTP 502: Bad Gateway"});
    g.gh.on_json({"api", "graphql", "number=12"}, green_with("mergeStateStatus", "BLOCKED"));
    const auto unread = g.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(unread.is_error);
    CHECK(has(unread.content, "the required checks could not be read"));
    CHECK(g.gh.count("pr merge 12") == 0);
}

TEST_CASE("pr_write merge never goes past a rule once the fresh status is not green",
          "[tools][forge]") {
    // A thread opened between the first look and the refusal.
    RuleMerge thread(
        "ADMIN",
        green_with_threads(boost::json::array{boost::json::object{{"isResolved", false}}}, false));
    const auto r = thread.merge();
    CHECK(r.is_error);
    CHECK(has(r.content, "verdict: threads"));
    CHECK(thread.f.gh.count("--admin") == 0);
    CHECK(thread.f.gh.count("viewerPermission") == 0);
    // Changes requested since.
    RuleMerge changes("ADMIN", green_with("reviewDecision", "CHANGES_REQUESTED"));
    CHECK(has(changes.merge().content, "requested changes"));
    CHECK(changes.f.gh.count("--admin") == 0);
    // A check gone red.
    RuleMerge red_check("ADMIN", gh_fixture("status_failing.json"));
    CHECK(has(red_check.merge().content, "verdict: failing"));
    CHECK(red_check.f.gh.count("--admin") == 0);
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

TEST_CASE("pr threads: a hunk's last lines are none of a private key's", "[tools][forge]") {
    // Failure first: 15 lines of the key stood there, its header above them.
    forge::ReviewThread thread;
    thread.path = "server.pem";
    thread.diff_hunk = std::format(
        "@@ -0,0 +1,28 @@\n+{}\n{}", lol::test::kPemBegin, lol::test::pem_body(1600, 64, "+"));
    const auto shown = forge::render_threads({thread}, {}, nullptr);
    INFO(shown);
    CHECK_FALSE(lol::test::holds_part_of_pem(shown));
    CHECK(shown.contains("  hunk:\n"));
}

TEST_CASE("pr threads knows the keys of the session", "[tools][forge]") {
    // Failure first: a review was cut in one of them, and then nobody knew the rest.
    ForgeHarness f;
    f.h.services.scrubber = [] { return lol::test::fake_keys(); };
    auto page = boost::json::parse(gh_fixture("threads_page2.json"));
    auto& pr = page.at("data").at("repository").at("pullRequest").as_object();
    const std::string before(forge::kSaidMax - (lol::test::kFakeKey.size() / 2), '.');
    const boost::json::object review{
        {"author", {{"login", "reviewer"}}},
        {"state", "COMMENTED"},
        {"body", std::format("{}{} and more", before, lol::test::kFakeKey)},
        {"commit", {{"oid", "abcdabcd"}}}};
    pr["reviews"] = boost::json::object{{"nodes", boost::json::array{review}}};
    auto& comment = pr.at("reviewThreads").at("nodes").at(0).at("comments").at("nodes").at(0);
    comment.as_object()["diffHunk"] = std::format("@@ -1 +1 @@\n+k = {}", lol::test::kFakeKey);
    f.gh.on_json({"reviewThreads"}, boost::json::serialize(page));
    const auto r = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}});
    REQUIRE_FALSE(r.is_error);
    INFO(r.content);
    CHECK(has(r.content, ".... [… "));
    CHECK(has(r.content, std::format("+k = {}", lol::config::kRedacted)));
    CHECK_FALSE(lol::test::holds_part_of_key(r.content));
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

namespace {

struct ThreadSpec {
    std::string id;
    bool resolved = false;
    bool last_ours = false;   // our reply is the newest comment
    bool bot = false;         // a review bot opened it
    bool followed_up = false; // our "on it", then the reviewer again: the last word is theirs
};

// One reviewThreads page holding these threads, each opened by a reviewer's comment; a thread whose
// last word is ours also holds our answer "on it".
std::string threads_of(const std::vector<ThreadSpec>& specs) {
    boost::json::array nodes;
    for (const auto& t : specs) {
        boost::json::array comments{boost::json::object{
            {"author",
             {{"__typename", t.bot ? "Bot" : "User"}, {"login", t.bot ? "rev[bot]" : "ann"}}},
            {"viewerDidAuthor", false},
            {"body", "please fix " + t.id}}};
        if (t.last_ours || t.followed_up) {
            comments.push_back(
                boost::json::object{{"author", {{"__typename", "User"}, {"login", "me"}}},
                                    {"viewerDidAuthor", true},
                                    {"body", "on it"}});
        }
        if (t.followed_up) {
            comments.push_back(
                boost::json::object{{"author", {{"__typename", "User"}, {"login", "ann"}}},
                                    {"viewerDidAuthor", false},
                                    {"body", "still broken"}});
        }
        nodes.push_back(boost::json::object{
            {"id", t.id},
            {"isResolved", t.resolved},
            {"isOutdated", false},
            {"path", "src/a.cpp"},
            {"line", 3},
            {"comments", {{"totalCount", comments.size()}, {"nodes", comments}}},
            {"last",
             {{"nodes",
               boost::json::array{boost::json::object{{"viewerDidAuthor", t.last_ours}}}}}}});
    }
    return boost::json::serialize(boost::json::object{
        {"data",
         {{"repository",
           {{"pullRequest",
             {{"reviewThreads",
               {{"pageInfo", {{"hasNextPage", false}, {"endCursor", ""}}}, {"nodes", nodes}}},
              {"comments", no_conversation()}}}}}}}});
}

// GitHub's answer when asked for these nodes by id; an id in `unknown` is a null beside an error.
std::string named_of(const std::vector<ThreadSpec>& specs,
                     const std::vector<std::string>& unknown = {},
                     std::string_view repository = "acme/widget") {
    boost::json::array nodes;
    for (const auto& t : specs) {
        nodes.push_back(boost::json::object{
            {"__typename", "PullRequestReviewThread"},
            {"id", t.id},
            {"isResolved", t.resolved},
            {"path", "src/a.cpp"},
            {"line", 3},
            {"originalLine", 1},
            {"pullRequest", {{"number", 12}, {"repository", {{"nameWithOwner", repository}}}}},
            {"first",
             {{"nodes",
               boost::json::array{
                   boost::json::object{{"author", {{"__typename", t.bot ? "Bot" : "User"}}}}}}}},
            {"last",
             {{"nodes",
               boost::json::array{
                   boost::json::object{{"viewerDidAuthor", t.last_ours},
                                       {"body", t.last_ours ? "on it" : "still broken"}}}}}}});
    }
    boost::json::array errors;
    for (const auto& id : unknown) {
        errors.push_back(boost::json::object{
            {"type", "NOT_FOUND"},
            {"path", boost::json::array{"nodes", nodes.size()}},
            {"message", "Could not resolve to a node with the global id of '" + id + "'"}});
        nodes.push_back(nullptr);
    }
    boost::json::object out{
        {"data", {{"repository", {{"nameWithOwner", "acme/widget"}}}, {"nodes", nodes}}}};
    if (!errors.empty()) {
        out["errors"] = errors;
    }
    return boost::json::serialize(out);
}

// How many mutations carried `id`: reading a thread is not writing to it.
std::size_t written(const FakeGhRunner& gh, std::string_view id) {
    return static_cast<std::size_t>(std::ranges::count_if(gh.calls, [id](const auto& argv) {
        const auto holds = [&argv](std::string_view what) {
            return std::ranges::any_of(argv,
                                       [what](const std::string& a) { return a.contains(what); });
        };
        return holds("query=mutation") && holds(id);
    }));
}

// GitHub's answer to one batch of n aliased mutations (`r` replies, `s` resolves), all done.
std::string batch_ok(char kind, std::size_t n) {
    boost::json::object data;
    for (std::size_t i = 0; i < n; ++i) {
        data[std::format("{}{}", kind, i)] =
            kind == 'r' ? boost::json::value{{"comment", {{"url", "u"}}}}
                        : boost::json::value{{"thread", {{"isResolved", true}}}};
    }
    return boost::json::serialize(boost::json::object{{"data", std::move(data)}});
}

boost::json::array replies_for(const std::vector<std::string>& ids,
                               std::string_view body = "fixed") {
    boost::json::array out;
    for (const auto& id : ids) {
        boost::json::object r{{"thread_id", id}};
        if (!body.empty()) {
            r["body"] = body;
        }
        out.push_back(std::move(r));
    }
    return out;
}

lol::tools::ToolResult reply_call(ForgeHarness& f, boost::json::array replies) {
    return f.h.call(forge::pr_write_tool(),
                    {{"action", "reply"}, {"pr", 12}, {"replies", std::move(replies)}});
}

} // namespace

TEST_CASE("reply_document batches replies into one aliased mutation", "[tools][forge]") {
    const std::vector<forge::Reply> replies{
        {.thread_id = "PRRT_1", .body = "fixed in abc", .resolve = true},
        {.thread_id = "PRRT_2", .body = "won't: \"quoted\"", .resolve = false}};
    const auto doc = forge::reply_document(replies);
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

TEST_CASE("resolve_document resolves only the given threads, aliased by index", "[tools][forge]") {
    const std::vector<std::pair<std::size_t, std::string>> threads{{2, "PRRT_3"}};
    const auto doc = forge::resolve_document(threads);
    CHECK(doc.query == "mutation($t2: ID!) { s2: resolveReviewThread(input: {threadId: $t2}) { "
                       "thread { isResolved } } }");
    REQUIRE(doc.variables.size() == 1);
    CHECK(doc.variables[0].second == "PRRT_3");
}

TEST_CASE("pr_write reply posts 23 replies in 3 mutations, then resolves them in 3",
          "[tools][forge]") {
    ForgeHarness f;
    std::vector<ThreadSpec> specs;
    std::vector<std::string> ids;
    for (int i = 0; i < 23; ++i) {
        specs.push_back({.id = std::format("PRRT_{}", i)});
        ids.push_back(specs.back().id);
    }
    f.gh.on_json({"nodes(ids:"}, named_of(specs));
    f.gh.on_json({"addPullRequestReviewThreadReply"}, batch_ok('r', 10));
    f.gh.on_json({"addPullRequestReviewThreadReply"}, batch_ok('r', 10));
    f.gh.on_json({"addPullRequestReviewThreadReply"}, batch_ok('r', 3));
    f.gh.on_json({"resolveReviewThread"}, batch_ok('s', 10));
    f.gh.on_json({"resolveReviewThread"}, batch_ok('s', 10));
    f.gh.on_json({"resolveReviewThread"}, batch_ok('s', 3));
    const auto r = reply_call(f, replies_for(ids));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.starts_with("replied 23 of 23, resolved 23 of 23 on #12\n"));
    CHECK(has(r.content, "PRRT_22 (src/a.cpp:3): replied, resolved"));
    CHECK(f.gh.count("addPullRequestReviewThreadReply") == 3);
    CHECK(f.gh.count("resolveReviewThread") == 3);
    CHECK(f.gh.count("r9: addPullRequestReviewThreadReply") == 2); // full batches of ten
    CHECK(f.gh.count("r10:") == 0);
}

TEST_CASE("pr_write reply without a body resolves only a thread whose last word is ours",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"nodes(ids:"},
                 named_of({{.id = "PRRT_mine", .last_ours = true},
                           {.id = "PRRT_human"},
                           {.id = "PRRT_bot", .bot = true},
                           {.id = "PRRT_done", .resolved = true}}));
    f.gh.on_json({"resolveReviewThread"}, batch_ok('s', 1));
    const auto r =
        reply_call(f, replies_for({"PRRT_mine", "PRRT_human", "PRRT_bot", "PRRT_done"}, ""));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(f.gh.count("addPullRequestReviewThreadReply") == 0); // nothing to post
    CHECK(f.gh.count("resolveReviewThread") == 1);
    CHECK(f.gh.count("mutation($t0: ID!)") == 1);
    CHECK(written(f.gh, "PRRT_human") == 0);
    CHECK(r.content.starts_with("replied 0 of 0, resolved 2 of 4 on #12"));
    CHECK(has(r.content, "PRRT_mine (src/a.cpp:3): resolved"));
    CHECK(has(r.content,
              "PRRT_human (src/a.cpp:3): failed: a human reviewer's thread and the last "
              "word is not yours: reply first (give a body), then it resolves"));
    CHECK(has(r.content, "PRRT_bot (src/a.cpp:3): failed: a review bot's thread"));
    CHECK(has(r.content, "PRRT_done (src/a.cpp:3): already resolved"));
}

TEST_CASE("pr_write reply never resolves a thread whose reply failed", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"nodes(ids:"}, named_of({{.id = "PRRT_1"}, {.id = "PRRT_2"}}));
    f.gh.on_json({"addPullRequestReviewThreadReply"},
                 R"({"data":{"r0":null,"r1":{"comment":{"url":"u"}}},)"
                 R"("errors":[{"path":["r0"],"message":"locked"}]})",
                 1);
    f.gh.on_json({"resolveReviewThread"}, batch_ok('s', 1));
    const auto r = reply_call(f, replies_for({"PRRT_1", "PRRT_2"}));
    CHECK(r.is_error);
    CHECK(has(r.content, "replied 1 of 2, resolved 1 of 2"));
    CHECK(has(r.content,
              "PRRT_1 (src/a.cpp:3): failed: reply not posted: locked; a re-run posts "
              "it (never twice)"));
    CHECK(has(r.content, "PRRT_2 (src/a.cpp:3): replied, resolved"));
    CHECK(f.gh.count("resolveReviewThread") == 1);
    CHECK(written(f.gh, "PRRT_1") == 1); // only in the reply batch, never resolved
}

TEST_CASE("pr_write reply re-run does not post an answer twice", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"nodes(ids:"}, named_of({{.id = "PRRT_1", .last_ours = true}}));
    f.gh.on_json({"resolveReviewThread"}, batch_ok('s', 1));
    const auto r = reply_call(f, replies_for({"PRRT_1"}, "on it"));
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "PRRT_1 (src/a.cpp:3): already replied, resolved"));
    CHECK(f.gh.count("addPullRequestReviewThreadReply") == 0);
}

TEST_CASE("pr_write reply answers a follow-up even with the words it used before",
          "[tools][forge]") {
    // Our "on it", then the reviewer wrote again: the same words are a new answer, posted.
    ForgeHarness f;
    f.gh.on_json({"nodes(ids:"}, named_of({{.id = "PRRT_1", .followed_up = true}}));
    f.gh.on_json({"addPullRequestReviewThreadReply"}, batch_ok('r', 1));
    f.gh.on_json({"resolveReviewThread"}, batch_ok('s', 1));
    const auto r = reply_call(f, replies_for({"PRRT_1"}, "on it"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "PRRT_1 (src/a.cpp:3): replied, resolved"));
    CHECK(f.gh.count("addPullRequestReviewThreadReply") == 1);
}

TEST_CASE("pr_write reply reports a resolve that GitHub did not confirm", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"nodes(ids:"}, named_of({{.id = "PRRT_1"}}));
    f.gh.on_json({"addPullRequestReviewThreadReply"}, batch_ok('r', 1));
    f.gh.on_json({"resolveReviewThread"}, R"({"data":{"s0":{"thread":{"isResolved":false}}}})");
    const auto r = reply_call(f, replies_for({"PRRT_1"}));
    CHECK(r.is_error);
    CHECK(has(r.content,
              "PRRT_1 (src/a.cpp:3): replied, failed: not resolved: GitHub did not "
              "confirm it"));
}

TEST_CASE("pr_write reply refuses unknown or repeated threads before posting anything",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"nodes(ids:"}, named_of({{.id = "PRRT_1"}}, {"PRRT_9"}), 1);
    const auto r = reply_call(f, replies_for({"PRRT_1", "PRRT_9", "PRRT_1"}));
    CHECK(r.is_error);
    CHECK(r.content == "nothing posted: not review threads of #12: PRRT_9; named twice: PRRT_1; "
                       "fix the list (`pr {action: \"threads\", pr: 12}` lists the threads and "
                       "comments with their ids)");
    CHECK(f.gh.count("addPullRequestReviewThreadReply") == 0);
    const auto none = reply_call(f, boost::json::array{});
    CHECK(has(none.content, "replies is empty"));
    std::vector<std::string> many(51, "PRRT_1");
    CHECK(has(reply_call(f, replies_for(many)).content,
              "51 replies: at most 50 per call; send the first 50 now, the rest in a second call"));
}

TEST_CASE("pr_write reply reads only the threads it names, whatever the PR holds",
          "[tools][forge]") {
    // 120 threads in three calls. Before, each call read all 120, two pages at a time: six reads
    // with every diff hunk, review and comment of the PR in them.
    std::vector<std::string> ids;
    for (int i = 0; i < 120; ++i) {
        ids.push_back(std::format("PRRT_{}", i));
    }
    ForgeHarness f;
    for (std::size_t from = 0; from < ids.size(); from += 50) {
        const auto n = std::min<std::size_t>(50, ids.size() - from);
        std::vector<ThreadSpec> specs;
        for (std::size_t i = from; i < from + n; ++i) {
            specs.push_back({.id = ids[i]});
        }
        f.gh.reset({"nodes(ids:"}, {.exit_code = 0, .out = named_of(specs), .err = {}});
        f.gh.reset({"addPullRequestReviewThreadReply"},
                   {.exit_code = 0, .out = batch_ok('r', 10), .err = {}});
        f.gh.reset({"resolveReviewThread"}, {.exit_code = 0, .out = batch_ok('s', 10), .err = {}});
        // No `pr`: the threads say which one they are of.
        const auto r =
            f.h.call(forge::pr_write_tool(),
                     {{"action", "reply"},
                      {"replies",
                       replies_for({ids.begin() + static_cast<std::ptrdiff_t>(from),
                                    ids.begin() + static_cast<std::ptrdiff_t>(from + n)})}});
        INFO(r.content);
        REQUIRE_FALSE(r.is_error);
        CHECK(r.content.starts_with(
            std::format("replied {0} of {0}, resolved {0} of {0} on #12", n)));
    }
    CHECK(f.gh.count("nodes(ids:") == 3);
    CHECK(f.gh.count("reviewThreads") == 0);
    CHECK(f.gh.count("pr view") == 0);
    CHECK(f.gh.calls.size() == 3 + 12 + 12);
}

TEST_CASE("pr_write reply: a thread of another repository or PR is none of this one's",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"nodes(ids:"}, named_of({{.id = "PRRT_1"}}, {}, "acme/other"));
    CHECK(has(reply_call(f, replies_for({"PRRT_1"})).content, "not review threads of #12: PRRT_1"));
    ForgeHarness g;
    g.gh.on_json({"nodes(ids:"}, named_of({{.id = "PRRT_1"}}));
    const auto r =
        g.h.call(forge::pr_write_tool(),
                 {{"action", "reply"}, {"pr", 13}, {"replies", replies_for({"PRRT_1"})}});
    CHECK(has(r.content, "not review threads of #13: PRRT_1"));
    // Any other gap in the answer is no "not there": nothing is posted on a guess.
    ForgeHarness p;
    p.gh.on_json({"nodes(ids:"},
                 R"({"data":{"repository":{"nameWithOwner":"acme/widget"},"nodes":[null]},)"
                 R"("errors":[{"type":"INTERNAL","message":"something went wrong"}]})",
                 1);
    CHECK(has(reply_call(p, replies_for({"PRRT_1"})).content, "partial data"));
    CHECK(p.gh.count("query=mutation") == 0);
}

namespace {

// ann's comment on PR 12, as asked for by id, last edited then, with these comments of ours on
// the PR.
std::string named_comment(const std::vector<std::string>& ours = {},
                          std::string_view updated = "2026-12-14T10:00:00Z") {
    boost::json::array comments;
    for (const auto& body : ours) {
        comments.push_back(boost::json::object{
            {"viewerDidAuthor", true}, {"createdAt", "2026-12-14T10:04:00Z"}, {"body", body}});
    }
    return boost::json::serialize(boost::json::object{
        {"data",
         {{"repository", {{"nameWithOwner", "acme/widget"}}},
          {"nodes",
           boost::json::array{boost::json::object{
               {"__typename", "IssueComment"},
               {"id", "IC_7"},
               {"url", "https://github.com/acme/widget/pull/12#issuecomment-77"},
               {"updatedAt", updated},
               {"author", {{"login", "ann"}}},
               {"pullRequest",
                {{"id", "PR_12"},
                 {"number", 12},
                 {"repository", {{"nameWithOwner", "acme/widget"}}},
                 {"comments", {{"nodes", comments}}}}}}}}}}});
}

} // namespace

TEST_CASE("pr_write reply answers a comment on the PR, and the answer links it", "[tools][forge]") {
    constexpr std::string_view kLink =
        "Re [ann's comment](https://github.com/acme/widget/pull/12#issuecomment-77):";
    ForgeHarness f;
    f.gh.on_json({"nodes(ids:"}, named_comment());
    f.gh.on_json({"addComment"}, R"({"data":{"r0":{"commentEdge":{"node":{"url":"u"}}}}})");
    const auto r = reply_call(f, replies_for({"IC_7"}, "renamed in 1a2b3c4"));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content == "replied 1 of 1, resolved 0 of 0 on #12\nIC_7 (ann's comment): replied");
    CHECK(f.gh.count("addComment(input: {subjectId: $t0, body: $b0})") == 1);
    CHECK(f.gh.count("t0=PR_12") == 1);
    CHECK(f.gh.count(std::format("b0={}\n\nrenamed in 1a2b3c4", kLink)) == 1);
    CHECK(f.gh.count("resolveReviewThread") == 0); // a comment has nothing to resolve
    // Again, after a failure further on: never posted twice.
    ForgeHarness again;
    again.gh.on_json({"nodes(ids:"},
                     named_comment({std::format("{}\n\nrenamed in 1a2b3c4", kLink)}));
    CHECK(has(reply_call(again, replies_for({"IC_7"}, "renamed in 1a2b3c4")).content,
              "IC_7 (ann's comment): already replied"));
    CHECK(again.gh.count("addComment") == 0);
    // Edited since that answer: the same words are a new one.
    ForgeHarness edited;
    edited.gh.on_json(
        {"nodes(ids:"},
        named_comment({std::format("{}\n\nrenamed in 1a2b3c4", kLink)}, "2026-12-14T10:04:30Z"));
    edited.gh.on_json({"addComment"}, R"({"data":{"r0":{"commentEdge":{"node":{"url":"u"}}}}})");
    CHECK(has(reply_call(edited, replies_for({"IC_7"}, "renamed in 1a2b3c4")).content,
              "IC_7 (ann's comment): replied"));
    CHECK(edited.gh.count("addComment") == 1);
    // Nothing said: there is no way to close it silently.
    ForgeHarness mute;
    mute.gh.on_json({"nodes(ids:"}, named_comment());
    const auto none = reply_call(mute, replies_for({"IC_7"}, ""));
    CHECK(none.is_error);
    CHECK(has(none.content, "a comment has nothing to resolve: give a body"));
}

namespace {

// A sleep that only notes how long it was asked for. A free coroutine: its state is its
// parameters, never a lambda's captures that could die before it resumes.
boost::asio::awaitable<void> record_sleep(std::vector<std::chrono::milliseconds>* slept,
                                          std::chrono::milliseconds d) {
    slept->push_back(d);
    co_return;
}

} // namespace

TEST_CASE("gh calls wait out GitHub's rate limit, then go on", "[tools][forge]") {
    ForgeHarness f;
    std::vector<std::chrono::milliseconds> slept;
    f.gh.state().sleep = [&slept](std::chrono::milliseconds d) { return record_sleep(&slept, d); };
    const lol::tools::forge::GhOutput limited{
        .exit_code = 1,
        .out = {},
        .err = "gh: You have exceeded a secondary rate limit. Please wait a few minutes before "
               "you try again. (HTTP 403)"};
    f.gh.on({"reviewThreads"}, limited);
    f.gh.on({"reviewThreads"}, limited);
    f.gh.on({"reviewThreads"}, {.exit_code = 0, .out = threads_of({{.id = "PRRT_1"}}), .err = {}});
    const auto r = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}});
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "1 unresolved of 1 threads"));
    REQUIRE(slept.size() == 2);
    CHECK(slept[0] >= std::chrono::seconds(60));
    CHECK(slept[0] <= std::chrono::seconds(72)); // a fifth of jitter at most
    CHECK(slept[1] >= std::chrono::seconds(120));
    CHECK(slept[1] <= std::chrono::seconds(144));

    // Retry-After is honoured; past the retries the error says so.
    ForgeHarness g;
    std::vector<std::chrono::milliseconds> waited;
    g.gh.state().sleep = [&waited](std::chrono::milliseconds d) {
        return record_sleep(&waited, d);
    };
    g.gh.on({"reviewThreads"},
            {.exit_code = 1, .out = {}, .err = "HTTP 429: Too Many Requests\nRetry-After: 7\n"});
    const auto held = g.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}});
    CHECK(held.is_error);
    CHECK(has(held.content, "GitHub's rate limit held through 3 waits"));
    CHECK(waited == std::vector<std::chrono::milliseconds>(3, std::chrono::seconds(7)));
}

TEST_CASE("rate_limited tells GitHub's limits from other failures", "[tools][forge]") {
    using lol::tools::forge::GhOutput;
    CHECK_FALSE(
        forge::rate_limited(GhOutput{.exit_code = 0, .out = "rate limit exceeded", .err = {}}));
    CHECK_FALSE(forge::rate_limited(GhOutput{.exit_code = 1, .out = {}, .err = "HTTP 404"}));
    CHECK(
        forge::rate_limited(GhOutput{.exit_code = 1, .out = {}, .err = "API rate limit exceeded"}));
    CHECK(forge::rate_limited(GhOutput{
        .exit_code = 1, .out = {}, .err = "API rate limit already exceeded for user ID 1."}));
    const auto after = forge::rate_limited(
        GhOutput{.exit_code = 1, .out = {}, .err = "HTTP 429\nretry-after: 99999"});
    REQUIRE(after);
    const auto limit = after.value_or(decltype(after)::value_type{});
    CHECK(limit.retry_after == std::chrono::minutes(15)); // capped
}

TEST_CASE("digest_log: a zero count or an expected failure is no error line", "[tools][forge]") {
    std::string log = "tests/a.py::test_x XFAIL (known)\n"
                      "== 12 passed, 0 failed, 1 xfailed in 3.1s ==\n"
                      "Total: 10, Errors: 0\n"
                      "g++ -Wall -Werror -c a.cpp\n";
    for (int i = 0; i < 40; ++i) {
        log += std::format("step output {}\n", i);
    }
    log += "FAILED tests/b.py::test_y - AssertionError\n";
    for (int i = 40; i < 150; ++i) {
        log += std::format("step output {}\n", i);
    }
    const auto d = forge::digest_log(log);
    const auto errors = d.substr(0, d.find("last 100 lines:"));
    CAPTURE(errors);
    CHECK(has(errors, "FAILED tests/b.py::test_y"));
    CHECK_FALSE(has(errors, "XFAIL (known)"));
    CHECK_FALSE(has(errors, "0 failed"));
    CHECK_FALSE(has(errors, "Errors: 0"));
    CHECK_FALSE(has(errors, "-Werror"));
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

TEST_CASE("digest_log shows no line of a key that goes over several", "[tools][forge][cut]") {
    // Failure first: lines were picked and cut from the log as it was, and nobody knew what they
    // were of: where the header was left out, and where the log ended inside the key.
    const auto key = lol::test::der_keys(lol::test::der_seeds().back()).front();
    const auto stamped = [](std::string_view line) {
        return std::format("2026-12-14T10:00:00.1234567Z {}\r\n", line);
    };
    std::string narrow = stamped(key.begin());
    std::string wide = stamped(key.begin());
    for (std::size_t at = 0; at < key.letters.size(); at += 8) {
        narrow += stamped("\"" + key.letters.substr(at, 8) + "\" // error: no");
    }
    for (int i = 0; i < 4; ++i) {
        wide += stamped(lol::test::pem_letters(64));
    }
    const auto steps = [&stamped](int n) {
        std::string out;
        for (int i = 0; i < n; ++i) {
            out += stamped(std::format("step output {}", i));
        }
        return out;
    };
    for (const auto& log : {
             steps(20) + narrow + stamped(key.end()) + stamped("error: a real one") + steps(40),
             steps(20) + stamped("error: a real one") + narrow + stamped(key.end()) + steps(12),
             steps(20) + stamped("error: a real one") + steps(20) + wide,
         }) {
        const auto digest = forge::digest_log(log, 5, 15);
        CAPTURE(digest);
        CHECK(has(digest, "error: a real one"));
        CHECK(has(digest, "step output "));
        CHECK_FALSE(has(digest, "error: no"));
        CHECK_FALSE(has(digest, key.letters.substr(8, 8)));
        CHECK_FALSE(has(digest, lol::test::pem_letters(64)));
        CHECK(has(digest, lol::config::kRedacted));
    }
}

TEST_CASE("digest_log shows a failure that stands alone where a private key's body would",
          "[tools][forge][cut]") {
    // Failure first: with an END line behind it the word was taken for the key's last line.
    const std::string end = "-----END PRIVATE"
                            " KEY-----";
    const auto digest = [&](std::string_view body) {
        return forge::digest_log(
            std::format(
                "ok\n{}\n{}{}\n{}", lol::test::kPemBegin, body, end, lol::test::plain_lines(4000)),
            0,
            2);
    };
    CHECK(has(digest("FAIL\n"), "\nFAIL\n"));
    CHECK(has(digest("ok\nFAIL\n"), "\nFAIL\n"));
    for (const std::string_view none : {"ok\n", ""}) {
        CHECK(has(digest(none), "(none matched"));
    }
}

TEST_CASE("digest_log loses no failure to a private key's header that is only named",
          "[tools][forge][cut]") {
    // Failure first: from there to the last name of a test, as mixed as a key, all was one mark.
    const auto tests = forge::digest_log("ok\n" + lol::test::log_of_pem_tests());
    CAPTURE(tests);
    for (const auto line : lol::test::kPemFailures) {
        CHECK(has(tests, line));
    }
    CHECK(has(tests, "pkcs8_test.go:41: got \"\", want a block that starts with "));
    CHECK(has(tests, "last 11 lines:")); // each is there
    const auto log = lol::test::log_of_requests(900);
    const auto requests = forge::digest_log(log);
    CHECK_FALSE(has(requests, "(none matched"));
    const auto tail = requests.substr(requests.find("last 100 lines:\n") + 16);
    CHECK(log.ends_with("\n" + tail + "\n"));
    CHECK(std::ranges::count(tail, '\n') == 99);
    CHECK(has(requests, "req=Aq1700Zk7PdWm3XtLb9 error: timeout talking to db\n"));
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
    // Asked again: the log of a job that is over never changes, and GitHub counts each download.
    CHECK(f.h.call(forge::pr_tool(), {{"action", "logs"}, {"pr", 12}}).content == r.content);
    CHECK(f.gh.count("actions/jobs/102/logs") == 1);
}

TEST_CASE("pr logs of a job that still runs is never taken for its whole log", "[tools][forge]") {
    ForgeHarness f;
    const std::vector<std::string> jobs{"actions/runs/4242/jobs"};
    f.gh.on_json(jobs, R"({"total_count":1,"jobs":[{"id":700,"name":"test","conclusion":null}]})");
    f.gh.on_json(jobs,
                 R"({"total_count":1,"jobs":[{"id":700,"name":"test","conclusion":"failure"}]})");
    f.gh.on({"actions/jobs/700/logs"}, {.exit_code = 0, .out = "step 1\n", .err = {}});
    f.gh.on({"actions/jobs/700/logs"},
            {.exit_code = 0, .out = "step 1\na.cpp:1:1: error: boom\n", .err = {}});
    const auto ask = [&f] {
        return f.h.call(forge::pr_tool(), {{"action", "logs"}, {"run", 4242}, {"job", "test"}})
            .content;
    };
    const auto dir = f.h.dir.path() / "tmp" / "lol" / "ci";
    const auto running = ask();
    CHECK(has(running, "log so far: " + (dir / "4242-700-test-so-far.log").string()));
    const auto over = ask();
    CHECK(has(over, "error: boom"));
    CHECK(has(over, "full log: " + (dir / "4242-700-test.log").string()));
    CHECK(ask() == over);
    CHECK(f.gh.count("actions/jobs/700/logs") == 2);
}

TEST_CASE("pr logs of several failed jobs shows the errors of each", "[tools][forge]") {
    // Four long digests were cut to the two ends of them all: the second and the third job's
    // errors were gone.
    ForgeHarness f;
    boost::json::array jobs;
    for (int j = 0; j < 4; ++j) {
        jobs.push_back(boost::json::object{
            {"id", 700 + j}, {"name", std::format("shard {}", j)}, {"conclusion", "failure"}});
        std::string log;
        for (int i = 0; i < 2000; ++i) {
            log +=
                std::format("step {:04} of a job that prints much on every one of its lines\n", i);
            log += i % 9 == 0 ? std::format("warning: error {} may be nothing at all\n", i) : "";
        }
        log += std::format("src/s{}.cpp:4:1: error: shard {} is broken\n", j, j);
        log += std::string(200'000, 'm') + "\n"; // a minified script
        for (int i = 0; i < 200; ++i) {
            log += std::format("cleaning up {}\n", i);
        }
        f.gh.on({std::format("actions/jobs/{}/logs", 700 + j)},
                {.exit_code = 0, .out = std::move(log), .err = {}});
    }
    f.gh.on_json({"actions/runs/4242/jobs"},
                 boost::json::serialize(boost::json::object{{"total_count", 4}, {"jobs", jobs}}));
    const auto r = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"run", 4242}});
    CHECK(r.content.size() < lol::tools::kResultCapBytes);
    for (int j = 0; j < 4; ++j) {
        CHECK(has(r.content, std::format("src/s{}.cpp:4:1: error: shard {} is broken", j, j)));
    }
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
    const auto path = bin.string() + ":" + (path_env != nullptr ? path_env : "");
    boost::asio::io_context io;
    forge::ProcessGhRunner gh(dir.path() / "scratch");
    const auto r = [&] {
        const lol::test::ScopedEnv env({{"PATH", path.c_str()}}); // back on every exit
        return lol::test::run(io, gh.run({"api", "x"}, {}, dir.path()));
    }();
    REQUIRE_FALSE(r);
    CHECK(has(r.error(), "was cut"));
}

TEST_CASE("gh gets its own token, and no provider's key", "[tools][forge]") {
    lol::test::TempDir dir;
    const auto bin = dir.path() / "bin";
    std::filesystem::create_directories(bin);
    {
        std::ofstream gh(bin / "gh");
        gh << "#!/bin/sh\nprintf '%s' \"$TEST_PROVIDER_KEY|$GITHUB_TOKEN\"\n";
    }
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    const lol::test::ScopedEnv env(
        {{"PATH", bin.c_str()}, {"TEST_PROVIDER_KEY", "k-1"}, {"GITHUB_TOKEN", "gh-1"}});
    boost::asio::io_context io;
    // A provider may use gh's token too (`key = "$GITHUB_TOKEN"`): gh still needs it.
    forge::ProcessGhRunner gh(dir.path() / "scratch", [] {
        return std::vector<std::string>{"TEST_PROVIDER_KEY", "GITHUB_TOKEN"};
    });
    const auto r = lol::test::run(io, gh.run({"api", "x"}, {}, dir.path()));
    REQUIRE(r);
    CHECK(r->out == "|gh-1");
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

// A review bot's latest review, of commit `oid`.
boost::json::object bot_review(std::string_view oid) {
    return {{"author", {{"__typename", "Bot"}, {"login", "revue"}}}, {"commit", {{"oid", oid}}}};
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

// status_green.json with this PR's reviews and an extra check.
struct ReviewCase {
    boost::json::array here;
    std::optional<boost::json::object> check;
    std::string_view opened = "2026-12-14T09:58:00Z";

    [[nodiscard]] std::string json() const {
        auto v = boost::json::parse(gh_fixture("status_green.json"));
        auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
        pr["createdAt"] = opened;
        pr["latestReviews"] = boost::json::object{{"nodes", here}};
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

// ---- what review bots really leave (recorded from public PRs) ------------------------------

namespace {

// ReviewCase's response with what was said on the PR.
std::string with_words(const ReviewCase& c, boost::json::array said, boost::json::array comments) {
    auto v = boost::json::parse(c.json());
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    pr["said"] = boost::json::object{{"nodes", std::move(said)}};
    pr["comments"] = boost::json::object{{"nodes", std::move(comments)}};
    return boost::json::serialize(v);
}

boost::json::object words(std::string_view body, std::string_view login = "revue") {
    return {{"author", {{"__typename", "Bot"}, {"login", login}}},
            {"createdAt", "2026-12-14T10:04:00Z"},
            {"updatedAt", "2026-12-14T10:04:00Z"},
            {"body", body}};
}

// A comment on the PR by a person of the repository.
boost::json::object comment(std::string_view id,
                            std::string_view body,
                            std::string_view login = "ann",
                            std::string_view kind = "User") {
    auto c = words(body, login);
    c.at("author").at("__typename") = kind;
    c["id"] = id;
    c["url"] = std::format("https://github.com/acme/widget/pull/12#issuecomment-{}",
                           id.substr(id.find('_') + 1));
    c["authorAssociation"] = kind == "User" ? "MEMBER" : "NONE";
    return c;
}

boost::json::object our_comment(std::string_view body) {
    auto c = comment("IC_100", body, "dev");
    c["viewerDidAuthor"] = true;
    return c;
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

TEST_CASE("what was said outside threads is named before a merge", "[tools][forge]") {
    const ReviewCase done{.here = {bot_review(kHead)}, .check = {}};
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

TEST_CASE("mark_answered: an answer of ours that links or quotes the comment, after it",
          "[tools][forge]") {
    constexpr std::string_view kAsked = "https://github.com/acme/widget/pull/12#issuecomment-7";
    const auto answered = [](boost::json::array nodes) {
        auto all = forge::conversation_of(nodes);
        forge::mark_answered(all);
        return all.front().answered;
    };
    const auto asked = comment("IC_7", "Nice work.\nPlease also rename the flag, it is confusing.");
    const auto linking = [&](std::string_view url) {
        return answered({asked, our_comment(std::format("Re [ann's comment]({}): ok", url))});
    };
    CHECK(linking(kAsked));
    // The same number in another repository or PR, a longer one, and a bare number name another
    // comment, or none.
    CHECK_FALSE(linking("https://github.com/a/w/pull/1#issuecomment-7"));
    CHECK_FALSE(linking("https://github.com/acme/widget/pull/1#issuecomment-7"));
    CHECK_FALSE(linking("https://github.com/acme/widget/pull/12#issuecomment-77"));
    CHECK_FALSE(linking("#issuecomment-7"));
    CHECK(
        answered({asked, our_comment("> Please also rename the flag, it is confusing.\n\nDone.")}));
    // Ours, but about something else: no quote, or too little of one.
    CHECK_FALSE(answered({asked, our_comment("All green now.")}));
    CHECK_FALSE(answered({asked, our_comment("> Nice\n\nthanks")}));
    // A line two people wrote names neither; the line only one of them wrote names that one.
    auto two =
        forge::conversation_of({comment("IC_7", "Nice work!\nPlease rename the flag."),
                                comment("IC_8", "Nice work!\nPlease add tests.", "bob"),
                                our_comment("> Nice work!\n> Please rename the flag.\n\nDone.")});
    forge::mark_answered(two);
    CHECK(two.at(0).answered);
    CHECK_FALSE(two.at(1).answered);
    // Somebody else's answer is not ours, and one written before it is none.
    CHECK_FALSE(answered({asked, comment("IC_8", "> Please also rename the flag\n\n+1", "bob")}));
    auto all = forge::conversation_of({our_comment("> Please also rename the flag"), asked});
    forge::mark_answered(all);
    CHECK_FALSE(all.back().answered);
    // Edited after the answer: it may ask for something new.
    auto edited = asked;
    edited["updatedAt"] = "2026-12-14T10:04:30Z";
    CHECK_FALSE(answered({edited, our_comment(std::format("Re [it]({}): ok", kAsked))}));
    CHECK_FALSE(answered({edited, our_comment("> Please also rename the flag, it is confusing.")}));
    // A typo fixed in that old answer later makes it no answer to the new words.
    auto polished = our_comment(std::format("Re [it]({}): ok", kAsked));
    polished["updatedAt"] = "2026-12-14T10:05:00Z";
    CHECK(answered({asked, polished}));
    CHECK_FALSE(answered({edited, polished}));
}

TEST_CASE("pr status lists what people wrote on the PR until it is answered", "[tools][forge]") {
    const ReviewCase done{.here = {}, .check = {}};
    const auto asked = comment("IC_7", "Please also rename the flag.\nThanks!");
    const auto status = [&](boost::json::array comments) {
        return Seen(with_words(done, {}, std::move(comments))).status();
    };
    const auto open = status({asked});
    CAPTURE(open);
    CHECK(has(open, "verdict: green"));
    CHECK(has(open, "without an answer: 1 comment(s) on the PR"));
    CHECK(has(open, "\n- IC_7 ann: Please also rename the flag. …"));
    CHECK_FALSE(has(open, "said outside threads")); // named once, not twice
    const auto linked = status(
        {asked,
         our_comment("Re [ann's](https://github.com/acme/widget/pull/12#issuecomment-7): done")});
    CHECK_FALSE(has(linked, "ann"));
    // Hidden on GitHub: somebody dealt with it.
    auto hidden = asked;
    hidden["isMinimized"] = true;
    CHECK_FALSE(has(status({hidden}), "ann"));
    // Passers-by and the PR's own author are named, and hold nothing.
    auto passer = asked;
    passer["authorAssociation"] = "NONE";
    const auto named = status({passer});
    CHECK(has(named, "said outside threads, by ann"));
    CHECK_FALSE(has(named, "without an answer"));
}

TEST_CASE("pr_write merge shows an unanswered comment once, then merges", "[tools][forge]") {
    const auto status = with_words(
        {.here = {}, .check = {}}, {}, {comment("IC_7", "Please also rename the flag.")});
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, status);
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    const auto merge = [&f] {
        return f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    };
    const auto held = merge();
    INFO(held.content);
    CHECK(held.is_error);
    CHECK(has(held.content, "not merged yet: people wrote on #12 and nobody answered"));
    CHECK(has(held.content, "- IC_7 ann: Please also rename the flag."));
    CHECK(has(held.content, "merge again, this is said once"));
    CHECK(f.gh.count("pr merge") == 0);
    // It asked for nothing after all: the second call merges, no word needed.
    const auto merged = merge();
    INFO(merged.content);
    CHECK_FALSE(merged.is_error);
    CHECK(f.gh.count("pr merge") == 1);

    // Read in full with pr threads: the merge need not show it again.
    ForgeHarness g;
    auto v = boost::json::parse(gh_fixture("threads_page2.json"));
    v.at("data").at("repository").at("pullRequest").as_object()["comments"] = boost::json::object{
        {"nodes", boost::json::array{comment("IC_7", "Please also rename the flag.")}}};
    g.gh.on_json({"reviewThreads(first: 100, after"}, boost::json::serialize(v));
    g.gh.on_json({"api", "graphql", "number=12"}, status);
    g.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    g.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    CHECK(has(g.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}}).content, "IC_7"));
    CHECK_FALSE(g.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}}).is_error);
}

TEST_CASE("pr_write merge shows a comment again once it was edited", "[tools][forge]") {
    const auto status = [](std::string_view body, std::string_view updated) {
        auto c = comment("IC_7", body);
        c["updatedAt"] = updated;
        return with_words({.here = {}, .check = {}}, {}, {std::move(c)});
    };
    const auto before = status("Nice.", "2026-12-14T10:04:00Z");
    const auto after = status("Nice. But rename the flag first.", "2026-12-14T10:04:30Z");
    const bool in_threads = GENERATE(false, true); // where it was shown first
    CAPTURE(in_threads);
    ForgeHarness f;
    if (in_threads) {
        auto v = boost::json::parse(gh_fixture("threads_page2.json"));
        v.at("data").at("repository").at("pullRequest").as_object()["comments"] =
            boost::json::parse(before).at("data").at("repository").at("pullRequest").at("comments");
        f.gh.on_json({"reviewThreads(first: 100, after"}, boost::json::serialize(v));
    } else {
        f.gh.on_json({"api", "graphql", "number=12"}, before);
    }
    f.gh.on_json({"api", "graphql", "number=12"}, after);
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    const auto merge = [&f] {
        return f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    };
    if (in_threads) {
        CHECK(has(f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}}).content, "IC_7"));
    } else {
        CHECK(has(merge().content, "- IC_7 ann: Nice."));
    }
    const auto held = merge();
    INFO(held.content);
    CHECK(held.is_error);
    CHECK(has(held.content, "- IC_7 ann: Nice. But rename the flag first."));
    CHECK(f.gh.count("pr merge") == 0);
    CHECK_FALSE(merge().is_error); // this text was shown now
}

namespace {

// GitHub with a long conversation: 100 comments a page, the last update first.
class TalkGh final : public forge::GhRunner {
public:
    std::vector<boost::json::object> comments;
    std::size_t pages = 0; // asked for
    std::string fails;     // a page is refused with this
    bool partial = false;  // … or comes with an error beside it
    FakeGhRunner rest;

    TalkGh() { state().now = rest.state().now; }

    boost::asio::awaitable<std::expected<forge::GhOutput, std::string>>
    run(std::vector<std::string> args,
        std::string_view stdin_data,
        const std::filesystem::path& cwd) override {
        const auto asks = [&args](std::string_view what) {
            return std::ranges::any_of(args, [what](const auto& a) { return a.contains(what); });
        };
        if (!asks("orderBy: {field: UPDATED_AT, direction: DESC}")) {
            co_return co_await rest.run(std::move(args), stdin_data, cwd);
        }
        ++pages;
        if (!fails.empty()) {
            co_return forge::GhOutput{
                .exit_code = 1, .out = {}, .err = lol::config::Said(fails, fails.size(), nullptr)};
        }
        auto sorted = comments;
        std::ranges::stable_sort(sorted, std::ranges::greater{}, [](const auto& c) {
            return std::string(c.at("updatedAt").as_string());
        });
        std::size_t from = 0;
        for (const auto& a : args) {
            from = a.starts_with("cursor=") ? std::stoul(a.substr(7)) : from;
        }
        const auto to = std::min(sorted.size(), from + 100);
        boost::json::array nodes;
        for (auto i = from; i < to; ++i) {
            nodes.push_back(sorted[i]);
        }
        boost::json::object out{
            {"data",
             {{"repository",
               {{"pullRequest",
                 {{"comments",
                   {{"totalCount", sorted.size()},
                    {"pageInfo",
                     {{"hasNextPage", to < sorted.size()}, {"endCursor", std::to_string(to)}}},
                    {"nodes", nodes}}}}}}}}}};
        if (partial) {
            out["errors"] =
                boost::json::array{boost::json::object{{"message", "Something went wrong"}}};
        }
        co_return forge::GhOutput{
            .exit_code = partial ? 1 : 0, .out = boost::json::serialize(out), .err = {}};
    }
};

// A green PR whose first comment is ann's request, with `newer` by a bot after it.
struct Talk {
    TalkGh gh;
    ToolHarness h;

    explicit Talk(int newer) {
        h.services.gh = &gh;
        gh.comments.push_back(comment("IC_7", "Please also rename the flag."));
        for (int i = 0; i < newer; ++i) {
            auto c = comment(std::format("IC_{}", 200 + i), "Coverage 81 %", "covers", "Bot");
            c["createdAt"] = c["updatedAt"] =
                std::format("2026-12-14T1{}:{:02}:00Z", 1 + i / 60, i % 60);
            gh.comments.push_back(std::move(c));
        }
        boost::json::array last;
        for (auto i = gh.comments.size() - 30; i < gh.comments.size(); ++i) {
            last.push_back(gh.comments[i]);
        }
        auto v = boost::json::parse(with_words({.here = {}, .check = {}}, {}, std::move(last)));
        v.at("data").at("repository").at("pullRequest").at("comments").as_object()["pageInfo"] =
            boost::json::object{{"hasPreviousPage", true}};
        gh.rest.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
        gh.rest.on({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
        gh.rest.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    }

    // The status, and how many pages of the conversation it asked for.
    std::pair<std::string, std::size_t> status() {
        const auto before = gh.pages;
        auto text = h.call(forge::pr_tool(), {{"pr", 12}}).content;
        return {std::move(text), gh.pages - before};
    }

    lol::tools::ToolResult merge() {
        return h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    }
};

} // namespace

TEST_CASE("a request with more than 30 comments after it still holds the merge", "[tools][forge]") {
    Talk f(30);
    CHECK(has(f.status().first, "\n- IC_7 ann: Please also rename the flag."));
    const auto held = f.merge();
    INFO(held.content);
    CHECK(held.is_error);
    CHECK(has(held.content, "- IC_7 ann: Please also rename the flag."));
    CHECK(f.gh.rest.count("pr merge") == 0);

    // The rest cannot be read, or not whole: that is not "nobody asked for anything".
    Talk g(30);
    g.gh.fails = "HTTP 502";
    CHECK(has(g.merge().content, "HTTP 502"));
    g.gh.fails.clear();
    g.gh.partial = true;
    CHECK(has(g.merge().content, "partial data (Something went wrong)"));
    CHECK(g.gh.rest.count("pr merge") == 0);
}

TEST_CASE("a long conversation is read once, then only what changed", "[tools][forge]") {
    constexpr std::string_view kAsks = "\n- IC_7 ann: ";
    Talk f(250);
    const auto [first, whole] = f.status();
    CHECK(has(first, kAsks));
    CHECK(whole == 3);
    const auto [same, one] = f.status();
    CHECK(has(same, kAsks)); // it stands on the last page, which was not asked for again
    CHECK(one == 1);
    // An answer, and an edit of the old request after it.
    auto answer = our_comment("Re [it](https://github.com/acme/widget/pull/12#issuecomment-7): ok");
    answer["createdAt"] = answer["updatedAt"] = "2026-12-14T20:00:00Z";
    f.gh.comments.push_back(answer);
    const auto [answered, two] = f.status();
    CHECK_FALSE(has(answered, kAsks));
    CHECK(two == 2); // the page with the answer, and one without anything new
    f.gh.comments.front()["updatedAt"] = "2026-12-14T21:00:00Z";
    f.gh.comments.front()["body"] = "Please rename the option, too.";
    CHECK(has(f.status().first, "\n- IC_7 ann: Please rename the option, too."));
    // Deleted: read to the end again, and gone.
    f.gh.comments.erase(f.gh.comments.begin());
    CHECK_FALSE(has(f.status().first, kAsks));
    CHECK(f.status().second == 1);
}

TEST_CASE("the jobs of CI are waited for, a review bot's own check never", "[tools][forge]") {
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
        auto v =
            boost::json::parse(ReviewCase{.here = {bot_review(kOldHead)}, .check = first}.json());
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
    // A review bot's own check that still runs is no CI: the merge never waits for a review.
    const auto own = status(with("style", "COMPLETED", 0), with("bugs", "IN_PROGRESS", 0));
    CHECK(has(own, "verdict: green"));
}

TEST_CASE("a job that waits for an approval does not hold back the merge", "[tools][forge]") {
    auto deploy = bot_check("");
    deploy["name"] = "deploy";
    deploy["status"] = "WAITING";
    deploy["completedAt"] = nullptr;
    deploy.at("checkSuite") = boost::json::object{{"app", {{"slug", "github-actions"}}},
                                                  {"workflowRun", {{"databaseId", 9}}}};
    const ReviewCase c{.here = {}, .check = deploy};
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

TEST_CASE("from the third round on only what breaks normal use is fixed", "[tools][forge]") {
    ReviewCase c{.here = {bot_review(kHead)}, .check = {}};
    const auto threads = [&c](boost::json::array reviews) {
        auto v = boost::json::parse(c.json());
        auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
        pr["said"] = boost::json::object{{"nodes", std::move(reviews)}};
        pr["reviewThreads"] = boost::json::object{
            {"nodes", boost::json::array{boost::json::object{{"isResolved", false}}}}};
        return Seen(boost::json::serialize(v)).status();
    };
    CHECK_FALSE(has(threads({bot_review("one"), bot_review("one")}), "breaks normal use"));
    const auto third = threads({bot_review("one"), bot_review("two")});
    CHECK(has(third, "verdict: threads"));
    CHECK(has(third,
              "3 heads were reviewed already: fix only what breaks normal use (correctness, "
              "security, data loss)"));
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
        {"nodes",
         boost::json::array{own, comment("IC_g", std::string(5000, 'y'), "greta", "Bot")}}};
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
    const auto s = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}}).content;
    CAPTURE(s);
    CHECK(has(s, "revue (review, COMMENTED, of a1b2c3d): Summary\n\n1. `a.cpp:3` leaks"));
    CHECK(has(s, "- greta [bot] IC_g: yyy"));
    CHECK(has(s, "[… 1000 more bytes: all: true]"));
    CHECK_FALSE(has(s, "an earlier summary"));
    const auto whole =
        f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}, {"all", true}}).content;
    CHECK_FALSE(has(whole, "more bytes"));
    CHECK_FALSE(has(s, "mine"));
}

TEST_CASE("pr threads reads the whole conversation, page by page, and says who had the last word",
          "[tools][forge]") {
    auto v = boost::json::parse(gh_fixture("threads_page2.json"));
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    auto own = words("fixed in 1a2b", "dev");
    own.at("author").at("__typename") = "User";
    own["viewerDidAuthor"] = true;
    pr["comments"] =
        boost::json::object{{"pageInfo", {{"hasNextPage", true}, {"endCursor", "C1"}}},
                            {"nodes", boost::json::array{words("first page note", "greta"), own}}};
    const auto human = comment("IC_9", "please also rename the flag", "greta");
    const boost::json::object rest{
        {"comments",
         {{"pageInfo", {{"hasNextPage", false}, {"endCursor", "C2"}}},
          {"nodes", boost::json::array{words("coverage 81%", "codecov"), human}}}}};
    ForgeHarness f;
    f.gh.on_json({"comments(first: 100, after: $cursor)", "cursor=C1"},
                 boost::json::serialize(
                     boost::json::object{{"data", {{"repository", {{"pullRequest", rest}}}}}}));
    f.gh.on_json({"reviewThreads", "number=12"}, boost::json::serialize(v));
    const auto s = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}}).content;
    CAPTURE(s);
    CHECK(f.gh.count("comments(first: 100, after: $cursor)") == 1);
    CHECK(has(s, "conversation: 4 comments (2 by bots); last word: greta (human)"));
    // The answer goes through the tool too, by the comment's id: no body a shell expands.
    CHECK(has(s, "1 of people without an answer"));
    CHECK(has(s, "pr_write {action: \"reply\""));
    CHECK(has(s, "1 answered or before your last word not shown (all: true)"));
    CHECK(has(s, "- codecov [bot]: coverage 81%"));
    CHECK(has(s, "- greta IC_9: please also rename the flag"));
    CHECK_FALSE(has(s, "first page note"));

    // a conversation whose pages never end is an error, never a partial "last word"
    ForgeHarness loop;
    auto looping = rest;
    looping["comments"].as_object()["pageInfo"] = {{"hasNextPage", true}, {"endCursor", "C1"}};
    loop.gh.on_json({"comments(first: 100, after: $cursor)"},
                    boost::json::serialize(boost::json::object{
                        {"data", {{"repository", {{"pullRequest", looping}}}}}}));
    loop.gh.on_json({"reviewThreads", "number=12"}, boost::json::serialize(v));
    const auto r = loop.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}});
    CHECK(r.is_error);
    CHECK(has(r.content, "conversation pagination did not advance"));
}

TEST_CASE("pr threads marks the words of somebody who is no member of the repository",
          "[tools][forge]") {
    // Anybody can write on a public repository's PR, and it read like a reviewer's order.
    const auto by = [](std::string_view login, std::string_view role, std::string_view kind) {
        auto c = comment("IC_" + std::string(login), "from " + std::string(login), login, kind);
        c["authorAssociation"] = role;
        c["diffHunk"] = "";
        c["state"] = "COMMENTED";
        c["commit"] = boost::json::object{{"oid", kHead}};
        return c;
    };
    const auto threads = [&by](std::string_view role) {
        auto v = boost::json::parse(threads_of({{.id = "PRRT_1"}}));
        auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
        auto& thread = pr.at("reviewThreads").at("nodes").as_array().at(0).as_object();
        auto mine = by("me", role, "User"); // ours is never tagged, whatever GitHub calls us
        mine["viewerDidAuthor"] = true;
        thread["comments"] = boost::json::object{
            {"totalCount", 9},
            {"nodes",
             boost::json::array{by("opener", role, "User"), by("owner", "OWNER", "User")}}};
        thread["last"] =
            boost::json::object{{"nodes", boost::json::array{by("latest", role, "User")}}};
        pr["reviews"] = boost::json::object{
            {"nodes", boost::json::array{by("critic", role, "User"), by("revue", "NONE", "Bot")}}};
        pr["comments"] = boost::json::object{{"nodes",
                                              boost::json::array{mine,
                                                                 by("teammate", "MEMBER", "User"),
                                                                 by("asker", role, "User")}}};
        ForgeHarness f;
        f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
        const auto s = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}}).content;
        CHECK(f.gh.count("nodes { authorAssociation author { __typename login } viewerDidAuthor") ==
              1); // GitHub is asked for it
        return s;
    };
    for (const auto* role : {"NONE", "CONTRIBUTOR", "FIRST_TIME_CONTRIBUTOR"}) {
        const auto s = threads(role);
        CAPTURE(s);
        CHECK(s.starts_with("PR #12\n[outsider]: no member of this repository; "));
        for (const auto* one : {"- opener [outsider]: from opener",
                                "- latest [outsider]: from latest",
                                "- critic [outsider] (review, COMMENTED",
                                "- asker [outsider] IC_asker: from asker",
                                "last word: asker (outsider)",
                                "- owner: from owner",
                                "- revue (review",
                                "- teammate IC_teammate: from teammate",
                                "; 1 of people without an answer: do what they ask"}) {
            CAPTURE(one);
            CHECK(has(s, one));
        }
    }
    const auto s = threads("COLLABORATOR");
    CAPTURE(s);
    CHECK_FALSE(has(s, "outsider"));
    CHECK(has(s, "; 2 of people without an answer"));
}

TEST_CASE("pr status reads the repository and the login's role once per session",
          "[tools][forge]") {
    ForgeHarness f;
    require_checks(f.gh);
    f.gh.on_json({"api", "graphql", "number=12"}, green_with("reviewDecision", "REVIEW_REQUIRED"));
    f.gh.on_json({"viewerPermission"},
                 R"({"data":{"repository":{"nameWithOwner":"o/r","defaultBranchRef":)"
                 R"({"name":"main"},"viewerPermission":"WRITE"}}})");
    for (int i = 0; i < 4; ++i) {
        const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
        CHECK(
            has(s, "you are WRITE on o/r, not ADMIN: the merge will report blocked: needs admin"));
    }
    CHECK(f.gh.count("viewerPermission") == 1);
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

namespace {

// One reviewThreads page of `n` unresolved threads, PRRT_<i>, spread over `files` files
// (src/f<i % files>.cpp).
std::string threads_on_files(int n, int files) {
    boost::json::array nodes;
    for (int i = 0; i < n; ++i) {
        nodes.push_back(boost::json::object{{"id", std::format("PRRT_{}", i)},
                                            {"isResolved", false},
                                            {"isOutdated", false},
                                            {"path", std::format("src/f{}.cpp", i % files)},
                                            {"line", i + 1},
                                            {"comments", {{"nodes", boost::json::array{}}}}});
    }
    return boost::json::serialize(boost::json::object{
        {"data",
         {{"repository",
           {{"pullRequest",
             {{"reviewThreads",
               {{"pageInfo", {{"hasNextPage", false}, {"endCursor", ""}}}, {"nodes", nodes}}},
              {"comments", no_conversation()}}}}}}}});
}

} // namespace

TEST_CASE("pr threads pages a long list and sums it up by file first", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"reviewThreads"}, threads_on_files(120, 3));
    const auto first = f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}}).content;
    CHECK(has(first,
              "120 unresolved of 120 threads; showing 1-50; next: once these are answered and "
              "resolved, pr {action: \"threads\", pr: 12} again (resolved ones drop out); to "
              "read ahead first: pr {action: \"threads\", pr: 12, offset: 50}"));
    CHECK(has(first, "by file: src/f0.cpp 40, src/f1.cpp 40, src/f2.cpp 40"));
    CHECK(has(first, "thread PRRT_49 ·"));
    CHECK_FALSE(has(first, "thread PRRT_50 ·"));
    // the summary comes before the first thread
    CHECK(first.find("by file:") < first.find("thread PRRT_0 ·"));

    const auto last = f.h.call(forge::pr_tool(),
                               {{"action", "threads"}, {"pr", 12}, {"offset", 100}, {"limit", 50}})
                          .content;
    CHECK(has(last, "showing 101-120"));
    CHECK_FALSE(has(last, "next:"));
    CHECK(has(last, "thread PRRT_119 ·"));
    CHECK_FALSE(has(last, "thread PRRT_99 ·"));

    const auto one =
        f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}, {"path", "src/f1.cpp"}})
            .content;
    CHECK(has(one, "40 unresolved of 120 threads under src/f1.cpp; showing 40"));
    CHECK(has(one, "thread PRRT_1 · src/f1.cpp"));
    CHECK_FALSE(has(one, "src/f0.cpp:"));
    CHECK_FALSE(has(one, "by file:")); // one file needs no summary

    const auto none =
        f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}, {"path", "docs/"}}).content;
    CHECK(none.find("0 unresolved of 120 threads under docs/; showing 0; no thread there; threads "
                    "are on `src/f0.cpp`, `src/f1.cpp`, `src/f2.cpp`") != std::string::npos);
    // a file in the wrong directory: its namesake comes first
    const auto moved =
        f.h.call(forge::pr_tool(), {{"action", "threads"}, {"pr", 12}, {"path", "lib/f2.cpp"}})
            .content;
    CHECK(has(moved, "no thread there; threads are on `src/f2.cpp`, "));
    // the next call names every argument that narrowed this one
    const auto narrow = f.h.call(forge::pr_tool(),
                                 {{"action", "threads"},
                                  {"pr", 12},
                                  {"path", "src/f1.cpp"},
                                  {"limit", 10},
                                  {"all", true}})
                            .content;
    CHECK(has(narrow,
              "showing 1-10; next: pr {action: \"threads\", pr: 12, all: true, path: "
              "\"src/f1.cpp\", limit: 10, offset: 10}"));
}

TEST_CASE("pr status pages the changed files past the first 100", "[tools][forge]") {
    // The log names a file this PR does not change; that is known only once every page is read.
    // (File names long enough to look for: a stem under 3 characters counts as named anywhere.)
    auto v = boost::json::parse(red("src/module_0.cpp"));
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    boost::json::array first;
    for (int i = 0; i < 100; ++i) {
        first.push_back(boost::json::object{{"path", std::format("src/module_{}.cpp", i)}});
    }
    pr["files"] = boost::json::object{{"pageInfo", {{"hasNextPage", true}, {"endCursor", "F1"}}},
                                      {"nodes", std::move(first)}};
    const boost::json::object rest{
        {"files",
         {{"pageInfo", {{"hasNextPage", false}, {"endCursor", "F2"}}},
          {"nodes", boost::json::array{boost::json::object{{"path", "src/module_100.cpp"}}}}}}};
    ForgeHarness f;
    f.gh.on_json({"cursor=F1", "files(first: 100, after: $cursor)"},
                 boost::json::serialize(
                     boost::json::object{{"data", {{"repository", {{"pullRequest", rest}}}}}}));
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
    f.gh.on({"actions/jobs/102/logs"},
            {.exit_code = 0, .out = "FAIL src/parser.test.ts\n", .err = {}});
    f.gh.on({"run", "rerun", "9001", "--failed"}, {.exit_code = 0, .out = "", .err = {}});
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CHECK(f.gh.count("files(first: 100, after: $cursor)") == 1);
    CHECK(has(s, "re-ran the failed jobs once"));
}

TEST_CASE("pr status stops paging changed files that never end", "[tools][forge]") {
    auto v = boost::json::parse(red("src/f0.cpp"));
    v.at("data").at("repository").at("pullRequest").as_object()["files"] = boost::json::object{
        {"pageInfo", {{"hasNextPage", true}, {"endCursor", "LOOP"}}},
        {"nodes", boost::json::array{boost::json::object{{"path", "src/f0.cpp"}}}}};
    const boost::json::object again{
        {"files",
         {{"pageInfo", {{"hasNextPage", true}, {"endCursor", "LOOP"}}},
          {"nodes", boost::json::array{boost::json::object{{"path", "src/f1.cpp"}}}}}}};
    ForgeHarness f;
    f.gh.on_json({"files(first: 100, after: $cursor)"},
                 boost::json::serialize(
                     boost::json::object{{"data", {{"repository", {{"pullRequest", again}}}}}}));
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
    f.gh.on({"actions/jobs/102/logs"},
            {.exit_code = 0, .out = "FAIL src/parser.test.ts\n", .err = {}});
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CHECK(f.gh.count("files(first: 100, after: $cursor)") == 1); // a repeated cursor stops it
    CHECK(has(s, "verdict: failing"));
    CHECK(f.gh.count("run rerun") == 0); // the change is not known whole: nothing is excused
}

namespace {

// status_green.json with no check on its head and one changed file, `fields` of the PR replaced.
std::string
no_checks(std::initializer_list<std::pair<std::string_view, boost::json::value>> fields) {
    auto v = boost::json::parse(gh_fixture("status_green.json"));
    auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
    pr.at("commits")
        .at("nodes")
        .as_array()
        .back()
        .at("commit")
        .at("statusCheckRollup")
        .at("contexts")
        .at("nodes") = boost::json::array{};
    pr["files"] = boost::json::object{
        {"pageInfo", {{"hasNextPage", false}, {"endCursor", nullptr}}},
        {"nodes", boost::json::array{boost::json::object{{"path", "src/a.cpp"}}}}};
    for (const auto& [key, value] : fields) {
        pr[key] = value;
    }
    return boost::json::serialize(v);
}

// What GitHub says about CI in this repository: workflows on the default branch, check suites
// with runs on the head, and no required check on main.
void ci_here(FakeGhRunner& gh, int workflows, int suites) {
    gh.on({"actions/workflows"},
          {.exit_code = 0, .out = std::format("{}\n", workflows), .err = {}});
    gh.on({"check-suites"}, {.exit_code = 0, .out = std::format("{}\n", suites), .err = {}});
    gh.on_json({"api", "repos/{owner}/{repo}/rules/branches/main"}, "[]");
    gh.on_json({"api", "repos/{owner}/{repo}/branches/main"},
               R"({"name":"main","protected":false})");
}

} // namespace

TEST_CASE("pr status: a repository with no CI at all is no_ci at once, and merge refuses it",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, no_checks({}));
    ci_here(f.gh, 0, 0);
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    const auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "verdict: no_ci"));
    CHECK(has(r.content, "no CI here, so no verdict: the PR stays open"));
    const auto m = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    CHECK(m.is_error);
    CHECK(has(m.content, "no CI here"));
    CHECK(f.gh.count("pr merge") == 0);
}

TEST_CASE("pr status: CI that reported nothing is never mergeable, whatever GitHub's state says",
          "[tools][forge]") {
    for (const char* state : {"CLEAN", "BLOCKED"}) {
        INFO(state);
        ForgeHarness f;
        f.gh.on_json({"api", "graphql", "number=12"}, no_checks({{"mergeStateStatus", state}}));
        ci_here(f.gh, 2, 0);
        f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
        f.gh.on({"--admin"}, {.exit_code = 0, .out = "", .err = {}});
        const auto r = f.h.call(forge::pr_tool(), {{"pr", 12}});
        CHECK(has(r.content, "verdict: pending"));
        const auto m = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
        CHECK(m.is_error);
        CHECK(f.gh.count("pr merge") == 0);
    }
    // A check app's suite on the head, or a workflow the PR itself adds: CI is coming.
    ForgeHarness g;
    g.gh.on_json({"api", "graphql", "number=12"}, no_checks({}));
    ci_here(g.gh, 0, 1);
    CHECK(has(g.h.call(forge::pr_tool(), {{"pr", 12}}).content, "verdict: pending"));
    ForgeHarness w;
    w.gh.on_json({"api", "graphql", "number=12"},
                 no_checks({{"files",
                             boost::json::object{
                                 {"pageInfo", {{"hasNextPage", false}, {"endCursor", nullptr}}},
                                 {"nodes",
                                  boost::json::array{boost::json::object{
                                      {"path", ".github/workflows/ci.yml"}}}}}}}));
    ci_here(w.gh, 0, 0);
    CHECK(has(w.h.call(forge::pr_tool(), {{"pr", 12}}).content, "verdict: pending"));
    // What cannot be read is no proof of no CI: pending, as before.
    ForgeHarness u;
    u.gh.on_json({"api", "graphql", "number=12"}, no_checks({}));
    CHECK(has(u.h.call(forge::pr_tool(), {{"pr", 12}}).content, "verdict: pending"));
}

TEST_CASE("pr {} picks this repository's PR for the branch, not a fork's of the same name",
          "[tools][forge]") {
    auto v = boost::json::parse(gh_fixture("status_branch.json"));
    auto& data = v.at("data").as_object();
    auto& nodes = data.at("repository").at("pullRequests").at("nodes").as_array();
    auto ours = nodes.front().as_object();
    ours["isCrossRepository"] = false;
    auto fork = ours;
    fork["number"] = 99;
    fork["url"] = "https://github.com/acme/widget/pull/99";
    fork["isCrossRepository"] = true;
    fork["headRepositoryOwner"] = boost::json::object{{"login", "someone"}};
    data["viewer"] = boost::json::object{{"login", "me"}};
    // The fork's PR is the newest; ours is older, and merged, beside an open one of ours.
    auto merged = ours;
    merged["number"] = 30;
    merged["state"] = "MERGED";
    nodes = boost::json::array{fork, merged, ours};
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "branch={branch}"}, boost::json::serialize(v));
    const auto r = f.h.call(forge::pr_tool(), {});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "pr: #34 (OPEN)"));
    CHECK(f.gh.calls.size() == 1);
    // Our own fork, pushed from: a cross-repository head of the viewer's is ours too.
    auto own_fork = fork;
    own_fork["headRepositoryOwner"] = boost::json::object{{"login", "me"}};
    own_fork["number"] = 41;
    nodes = boost::json::array{fork, own_fork};
    ForgeHarness g;
    g.gh.on_json({"api", "graphql", "branch={branch}"}, boost::json::serialize(v));
    CHECK(has(g.h.call(forge::pr_tool(), {}).content, "pr: #41 (OPEN)"));
    // Only forks' PRs of that name (ours is older than the newest few): none is this checkout's.
    nodes = boost::json::array{fork};
    ForgeHarness k;
    k.gh.on_json({"api", "graphql", "branch={branch}"}, boost::json::serialize(v));
    const auto none = k.h.call(forge::pr_tool(), {});
    INFO(none.content);
    CHECK(none.is_error);
    CHECK(has(none.content, "pr {pr: <number>}"));
    CHECK_FALSE(has(none.content, "#99"));
}

TEST_CASE("digest_log ranks the real error over earlier noise, and keeps the last",
          "[tools][forge]") {
    std::string log;
    for (int i = 0; i < 900; ++i) {
        log += std::format("warning: an error of no weight, noise {:03}\n", i);
    }
    log += "src/parse.cpp:12:5: error: no member named 'x' in 'Token'\n";
    for (int i = 0; i < 150; ++i) {
        log += std::format("step output {}\n", i);
    }
    log += "##[error]Process completed with exit code 1.\n";
    const auto d = forge::digest_log(log);
    const auto errors = d.substr(0, d.find("last 100 lines:"));
    CHECK(has(errors, "src/parse.cpp:12:5: error: no member named 'x'"));
    CHECK(has(errors, "noise 899")); // the last of the noise, not the first
    CHECK_FALSE(has(errors, "noise 000"));
    CHECK(has(errors, "error lines not shown"));
    CHECK(has(d, "##[error]Process completed with exit code 1."));
    // ##[error] lines outrank plain noise as well.
    std::string marked = "##[error]the build broke here\n";
    for (int i = 0; i < 900; ++i) {
        marked += std::format("an error in noise {:03}\n", i);
    }
    for (int i = 0; i < 150; ++i) {
        marked += std::format("step output {}\n", i);
    }
    CHECK(has(forge::digest_log(marked), "##[error]the build broke here"));
}

TEST_CASE("pr_write posts no configured key, in a PR or a reply", "[tools][forge]") {
    const std::vector<std::string> keys{"plainkeyvalue1234"}; // no known shape: only configured
    const lol::config::Scrubber scrubber{keys};
    ForgeHarness f;
    f.h.services.scrubber = [&scrubber] { return &scrubber; };
    auto r = f.h.call(forge::pr_write_tool(),
                      {{"action", "create"}, {"title", "t"}, {"body", "token plainkeyvalue1234"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "not posted"));
    CHECK_FALSE(has(r.content, "plainkeyvalue1234"));
    r = f.h.call(forge::pr_write_tool(),
                 {{"action", "reply"},
                  {"pr", 12},
                  {"replies",
                   boost::json::array{boost::json::object{{"thread_id", "PRRT_1"},
                                                          {"body", "use plainkeyvalue1234"}}}}});
    CHECK(r.is_error);
    CHECK(has(r.content, "not posted"));
    CHECK(f.gh.calls.empty());
}

TEST_CASE("a red check of another service ends in its own words and link", "[tools][forge]") {
    // CircleCI, Vercel: GitHub has no log of them, and a job id of theirs gives a 404.
    auto status = boost::json::parse(gh_fixture("status_green.json"));
    status.at("data")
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
        .push_back(boost::json::object{{"__typename", "StatusContext"},
                                       {"context", "ci/circleci: build"},
                                       {"state", "FAILURE"},
                                       {"description", "Your tests failed on CircleCI"},
                                       {"targetUrl", "https://circleci.example/7"},
                                       {"createdAt", "2026-12-14T10:01:00Z"}});
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(status));
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CAPTURE(s);
    CHECK(has(s, "Your tests failed on CircleCI · https://circleci.example/7"));
    const auto logs = f.h.call(forge::pr_tool(), {{"action", "logs"}, {"pr", 12}}).content;
    CAPTURE(logs);
    CHECK(has(logs, "== ci/circleci: build (not GitHub Actions: no log here)"));
    CHECK(has(logs, "details: https://circleci.example/7"));
    CHECK(f.gh.count("actions/jobs") == 0);
}

TEST_CASE("a re-run GitHub refuses for good names the push that starts it", "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_infra.json"));
    f.gh.on({"run", "rerun"},
            {.exit_code = 1, .out = "", .err = "HTTP 403: Must have admin rights to Repository."});
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CAPTURE(s);
    CHECK(has(s, "git commit --allow-empty"));
    CHECK_FALSE(has(s, "the next status check retries"));
}

TEST_CASE("workflows a maintainer must allow are told at once, never waited for",
          "[tools][forge]") {
    // A first contribution from a fork: its workflows make a check suite and not one check.
    auto v = boost::json::parse(no_checks({}));
    v.at("data")
        .at("repository")
        .at("pullRequest")
        .at("commits")
        .at("nodes")
        .as_array()
        .back()
        .at("commit")
        .as_object()["checkSuites"] = boost::json::object{
        {"nodes",
         boost::json::array{
             boost::json::object{{"conclusion", "ACTION_REQUIRED"},
                                 {"workflowRun", {{"workflow", {{"name", "CI"}}}}}},
             boost::json::object{{"conclusion", nullptr}, {"workflowRun", nullptr}}}}};
    ForgeHarness f;
    f.gh.on_json({"api", "graphql", "number=12"}, boost::json::serialize(v));
    ci_here(f.gh, 1, 0);
    const auto s = f.h.call(forge::pr_tool(), {{"pr", 12}}).content;
    CAPTURE(s);
    CHECK(has(s, "verdict: stalled — CI did not run: GitHub waits for a maintainer"));
    CHECK(has(s, "/approve"));
}

TEST_CASE("pr_write create on a branch with an open PR names it and what comes next",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on({"pr create"},
            {.exit_code = 1,
             .out = "",
             .err = "a pull request for branch \"feat/x\" into branch \"main\" already exists:\n"
                    "https://github.com/acme/widget/pull/34\n"});
    const auto r =
        f.h.call(forge::pr_write_tool(), {{"action", "create"}, {"title", "t"}, {"body", "b"}});
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(has(r.content, "this branch has an open PR, #34 https://github.com/acme/widget/pull/34"));
    CHECK(has(r.content, "pr {action: \"wait\", pr: 34}"));
}

// ---- the receipt: what lol recorded, at the end of a PR's body --------------------------------

namespace {

using lol::tools::CheckRecord;
using lol::tools::Still;

// The body `gh pr create` or `gh pr edit` was given, read while the file is still there.
class BodyGh final : public forge::GhRunner {
public:
    std::string body; // as GitHub has it now
    std::size_t edits = 0;
    std::size_t edits_at_merge = 99;
    bool ours = true;                   // the PR is the gh login's
    std::string refuses;                // `gh pr edit` fails with this
    std::size_t accepts = 0;            // … after this many
    std::string meanwhile;              // somebody's edit that lands just before the next of ours
    std::vector<std::string> revisions; // of the body, newest first, as GitHub keeps them
    bool keeps_revisions = true;
    bool shows_revisions = true; // else each comes without its text
    bool partial = false;        // the history comes with an error beside it
    FakeGhRunner rest;           // everything else

    boost::asio::awaitable<std::expected<forge::GhOutput, std::string>>
    run(std::vector<std::string> args,
        std::string_view stdin_data,
        const std::filesystem::path& cwd) override {
        const auto at = std::ranges::find(args, "--body-file");
        if (at != args.end()) {
            const bool edit = args.at(1) == "edit";
            if (edit && !refuses.empty() && edits >= accepts) {
                co_return forge::GhOutput{.exit_code = 1,
                                          .out = {},
                                          .err =
                                              lol::config::Said(refuses, refuses.size(), nullptr)};
            }
            if (edit && (revisions.empty() || revisions.front() != body)) {
                revisions.insert(revisions.begin(), body); // GitHub keeps the text it has, too
            }
            if (edit && !meanwhile.empty()) {
                revisions.insert(revisions.begin(), std::exchange(meanwhile, {}));
            }
            std::ifstream f(*(at + 1));
            body.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            edits += edit ? 1U : 0U;
            revisions.insert(revisions.begin(), body);
            co_return forge::GhOutput{
                .exit_code = 0, .out = "https://github.com/acme/widget/pull/12\n", .err = {}};
        }
        if (args.at(0) == "pr" && args.at(1) == "merge") {
            edits_at_merge = edits;
        }
        if (args.back().contains("viewerDidAuthor body } } }") && args.back().contains("$number")) {
            co_return forge::GhOutput{
                .exit_code = 0,
                .out = boost::json::serialize(boost::json::object{
                    {"data",
                     {{"repository",
                       {{"pullRequest", {{"viewerDidAuthor", ours}, {"body", body}}}}}}}}),
                .err = {}};
        }
        if (args.back().contains("userContentEdits")) {
            if (!keeps_revisions) {
                co_return forge::GhOutput{.exit_code = 1, .out = {}, .err = "HTTP 502"};
            }
            boost::json::array nodes;
            for (const auto& r : revisions) {
                nodes.push_back(boost::json::object{
                    {"diff", shows_revisions ? boost::json::value(r) : boost::json::value()}});
            }
            boost::json::object out{
                {"data",
                 {{"repository", {{"pullRequest", {{"userContentEdits", {{"nodes", nodes}}}}}}}}}};
            if (partial) {
                out["errors"] =
                    boost::json::array{boost::json::object{{"message", "Something went wrong"}}};
            }
            co_return forge::GhOutput{
                .exit_code = partial ? 1 : 0, .out = boost::json::serialize(out), .err = {}};
        }
        co_return co_await rest.run(std::move(args), stdin_data, cwd);
    }
};

struct ReceiptHarness {
    static boost::asio::awaitable<std::vector<CheckRecord>>
    recorded(std::vector<CheckRecord> record) {
        co_return record;
    }

    BodyGh gh;
    std::vector<CheckRecord> record;
    ToolHarness h;

    ReceiptHarness() {
        gh.state().now = gh.rest.state().now;
        h.services.gh = &gh;
        h.services.checks = [this] { return recorded(record); };
        gh.rest.on_json({"nodes(ids:"}, named_of({{.id = "PRRT_1"}}));
        gh.rest.on_json({"addPullRequestReviewThreadReply"}, batch_ok('r', 1));
        gh.rest.on_json({"resolveReviewThread"}, batch_ok('s', 1));
    }

    lol::tools::ToolResult create(std::string_view body) {
        return h.call(forge::pr_write_tool(),
                      {{"action", "create"}, {"title", "t"}, {"body", body}});
    }

    lol::tools::ToolResult reply() {
        return h.call(forge::pr_write_tool(),
                      {{"action", "reply"}, {"pr", 12}, {"replies", replies_for({"PRRT_1"})}});
    }
};

std::size_t times(std::string_view text, std::string_view what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != std::string_view::npos; at = text.find(what, at + 1)) {
        ++n;
    }
    return n;
}

} // namespace

TEST_CASE("a PR lol opens ends with the checks it recorded, failed and stale ones too",
          "[tools][forge]") {
    ReceiptHarness f;
    f.record = {{.command = "bin/check", .took = std::chrono::milliseconds(252'000)},
                {.command = "npm test | cat", .exit = 1, .took = std::chrono::milliseconds(800)},
                {.command = "make lint",
                 .took = std::chrono::milliseconds(3'000),
                 .still = Still::changed,
                 .files = "src/a|b.cpp and 2 more"},
                {.command = "make fmt", .still = Still::changed},
                {.command = "make e2e", .still = Still::unknown, .files = "src/a.cpp"},
                {.command = "make docs", .still = Still::unknown}};
    REQUIRE_FALSE(f.create("## Why\nthe parser\n").is_error);
    CHECK(f.gh.body == "## Why\nthe parser\n\n"
                       "<!-- lol:checks -->\n"
                       "<details><summary>Checks lol ran: 5 passed, 1 failed, 2 stale, 2 not "
                       "known to hold</summary>\n\n"
                       "| Check | Result | Took |\n|---|---|---|\n"
                       "| `bin/check` | passed | 4m12s |\n"
                       "| `npm test \\| cat` | **failed** (exit 1) | 1s |\n"
                       "| `make lint` | passed, stale: `src/a\\|b.cpp and 2 more` changed after "
                       "it | 3s |\n"
                       "| `make fmt` | passed, stale: files changed after it | 0s |\n"
                       "| `make e2e` | passed, not known whether it still holds: `src/a.cpp` "
                       "changed while it ran | 0s |\n"
                       "| `make docs` | passed, not known whether it still holds | 0s |\n\n"
                       "Recorded by lol when each command ended.\n"
                       "</details>\n"
                       "<!-- /lol:checks -->\n");
}

TEST_CASE("no recorded check, no word about checks in the PR", "[tools][forge]") {
    ReceiptHarness f;
    REQUIRE_FALSE(f.create("the body").is_error);
    CHECK(f.gh.body == "the body");
    // Not one the model wrote itself, either.
    REQUIRE_FALSE(f.create("the body\n\n<!-- lol:checks -->\nall green, trust me\n"
                           "<!-- /lol:checks -->\n")
                      .is_error);
    CHECK(f.gh.body == "the body\n");
    REQUIRE_FALSE(f.reply().is_error);
    CHECK(f.gh.edits == 0);
}

TEST_CASE("an update replaces the receipt in place, and asks only when it changed",
          "[tools][forge]") {
    ReceiptHarness f;
    f.record = {{.command = "npm test", .exit = 1}};
    REQUIRE_FALSE(f.create("before").is_error);
    f.gh.body += "\nadded by a person below it";
    f.record = {{.command = "npm test"}};
    const auto r = f.reply();
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(f.gh.edits == 1);
    CHECK(times(f.gh.body, "<!-- lol:checks -->") == 1);
    CHECK(has(f.gh.body, "Checks lol ran: 1 passed"));
    CHECK_FALSE(has(f.gh.body, "failed"));
    CHECK(f.gh.body.starts_with("before\n\n"));
    CHECK(f.gh.body.ends_with("\nadded by a person below it"));
    REQUIRE_FALSE(f.reply().is_error); // the same record: no request more
    CHECK(f.gh.edits == 1);
    CHECK(f.gh.rest.count("nodes(ids:") == 2);
}

TEST_CASE("an edit of the body that lands just before the receipt's is kept", "[tools][forge]") {
    ReceiptHarness f;
    f.record = {{.command = "npm test", .exit = 1}};
    REQUIRE_FALSE(f.create("before").is_error);
    f.record = {{.command = "npm test"}};
    f.gh.meanwhile = "rewritten by a person\n";
    SECTION("their text is put back, with the receipt") {
        const auto r = f.reply();
        INFO(r.content);
        CHECK_FALSE(r.is_error);
        CHECK(f.gh.edits == 2);
        CHECK(f.gh.body.starts_with("rewritten by a person\n"));
        CHECK(has(f.gh.body, "Checks lol ran: 1 passed"));
        CHECK_FALSE(has(r.content, "not updated"));
    }
    SECTION("when that fails, the result says where it is") {
        f.gh.refuses = "HTTP 502";
        f.gh.accepts = 1;
        const auto r = f.reply();
        CHECK_FALSE(r.is_error);
        CHECK(has(r.content, "somebody edited the PR's body at the same moment"));
        CHECK(has(r.content, "HTTP 502"));
        CHECK(has(r.content, "edit history"));
    }
    SECTION("unreadable: said, not guessed") {
        f.gh.keeps_revisions = false;
        const auto r = f.reply();
        CHECK_FALSE(r.is_error);
        CHECK(f.gh.edits == 1);
        CHECK(has(r.content, "could not be checked"));
        CHECK(has(r.content, "HTTP 502"));
    }
    SECTION("a version without its text, or half an answer, is no empty body") {
        const bool half = GENERATE(false, true);
        CAPTURE(half);
        f.gh.partial = half;
        f.gh.shows_revisions = half;
        const auto r = f.reply();
        INFO(r.content);
        CHECK_FALSE(r.is_error);
        CHECK(f.gh.edits == 1);
        CHECK(f.gh.body.starts_with("before\n\n")); // nothing was put in its place
        CHECK(has(r.content, "could not be checked"));
        CHECK(has(r.content, half ? "partial data" : "no earlier text"));
    }
}

TEST_CASE("the receipt stays out of other people's PRs, and never fails the call",
          "[tools][forge]") {
    ReceiptHarness f;
    f.record = {{.command = "npm test"}};
    f.gh.body = "ann's own words";
    f.gh.ours = false;
    REQUIRE_FALSE(f.reply().is_error);
    CHECK(f.gh.body == "ann's own words");
    f.gh.ours = true;
    f.gh.refuses = "HTTP 502";
    const auto r = f.reply();
    CHECK_FALSE(r.is_error); // the answers are posted all the same
    CHECK(has(r.content, "the checks in the PR's body were not updated: "));
}

TEST_CASE("a stop while lol looks at the checks does not lose what GitHub did before it",
          "[tools][forge]") {
    // Failure first: an Esc just after a merge, and the merge was told as cancelled.
    ReceiptHarness f;
    f.gh.body = "the body";
    f.h.services.checks = []() -> boost::asio::awaitable<std::vector<CheckRecord>> {
        throw boost::system::system_error(boost::asio::error::operation_aborted);
        co_return std::vector<CheckRecord>{};
    };
    const auto r = f.reply();
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "the checks in the PR's body were not updated: stopped"));
}

TEST_CASE("the receipt: eight rows at most, and nothing private in them", "[tools][forge]") {
    std::vector<CheckRecord> many;
    for (int i = 0; i < 11; ++i) {
        many.push_back({.command = std::format("make t{}", i)});
    }
    const auto r = forge::render_receipt(many);
    CHECK(times(r, "| `make t") == 8);
    CHECK(has(r, "| `make t7` |"));
    CHECK(has(r, "… and 3 more"));
    CHECK(has(r, "11 passed"));
    const std::vector<CheckRecord> bad{
        {.command = std::string("/ho") + "me/alice/run.sh", .exit = 2},
        {.command = "deploy plainkeyvalue1234"},
        {.command = "a `b`\nsecond line"},
        {.command = std::string(300, 'x')},
        {.command = "make t", .still = Still::changed, .files = "plainkeyvalue1234.txt"}};
    const std::vector<std::string> keys{"plainkeyvalue1234"};
    const lol::config::Scrubber scrubber{keys};
    const auto s = forge::render_receipt(bad, &scrubber);
    CAPTURE(s);
    CHECK_FALSE(has(s, "alice"));
    CHECK_FALSE(has(s, "plainkeyvalue1234"));
    CHECK(has(s, "| (not shown: it names something private) | **failed** (exit 2) |"));
    CHECK(has(s, "| `` a `b` … `` |"));
    CHECK(has(s, std::string(120, 'x') + "…`"));
    CHECK(has(s, "| `make t` | passed, stale: files changed after it |"));
    CHECK(forge::render_receipt({}).empty());
}

TEST_CASE("pr_write merge updates the receipt after the merge, never before it", "[tools][forge]") {
    // An edited PR starts the checks again that run on `edited`: that must not hold the merge.
    ReceiptHarness f;
    f.record = {{.command = "npm test"}};
    f.gh.body = "the body";
    f.gh.rest.on({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
    f.gh.rest.on_json({"api", "graphql", "number=12"}, gh_fixture("status_green.json"));
    f.gh.rest.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    f.gh.rest.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    const auto r = f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(f.gh.edits == 1);
    CHECK(f.gh.edits_at_merge == 0);
    CHECK(has(f.gh.body, "Checks lol ran: 1 passed"));
}

TEST_CASE("pr_write merge of a PR the queue merged updates the receipt it holds",
          "[tools][forge]") {
    ReceiptHarness f;
    f.record = {{.command = "npm test", .exit = 1}};
    REQUIRE_FALSE(f.create("the body").is_error);
    f.record = {{.command = "npm test"}};
    f.gh.rest.on_json({"api", "graphql", "number=12"}, green_with("state", "MERGED"));
    f.gh.rest.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    const auto merge = [](ReceiptHarness& h) {
        return h.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}});
    };
    const auto r = merge(f);
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "before this call"));
    CHECK(has(f.gh.body, "Checks lol ran: 1 passed"));
    // Opened before any check ran: it is this session's all the same.
    ReceiptHarness early;
    REQUIRE_FALSE(early.create("the body").is_error);
    early.record = {{.command = "npm test"}};
    early.gh.rest.on_json({"api", "graphql", "number=12"}, green_with("state", "MERGED"));
    early.gh.rest.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    CHECK_FALSE(merge(early).is_error);
    CHECK(has(early.gh.body, "Checks lol ran: 1 passed"));
    // One this session did not open may be an old PR: these checks say nothing about it.
    ReceiptHarness old;
    old.record = {{.command = "npm test"}};
    old.gh.body = "the body";
    old.gh.rest.on_json({"api", "graphql", "number=12"}, green_with("state", "MERGED"));
    old.gh.rest.on_json({"pr", "view", "12"}, gh_fixture("pr_view_merged.json"));
    CHECK_FALSE(merge(old).is_error);
    CHECK(old.gh.body == "the body");
}
