#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/ci_logs.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/gh.hpp"
#include "lol/tools/forge/reply.hpp"
#include "lol/tools/forge/threads.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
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

    ForgeHarness() { h.services.gh = &gh; }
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
    CHECK(f.gh.calls.size() == 1);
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
                              forge::rerun_infra_once(f.gh, *s, cwd),
                              [&notes](const std::exception_ptr& e, std::string note) {
                                  REQUIRE_FALSE(e);
                                  notes.push_back(std::move(note));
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

TEST_CASE("pr_write merge with admin is still refused while a review thread is unresolved",
          "[tools][forge]") {
    ForgeHarness f;
    f.gh.on_json(
        {"api", "graphql", "number=12"},
        green_with_threads(boost::json::array{boost::json::object{{"isResolved", false}}}, false));
    const auto r =
        f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}, {"admin", true}});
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
    CHECK(has(r.content, "branch deleted"));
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
    const auto r =
        f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}, {"admin", true}});
    CHECK(r.is_error);
    CHECK(has(r.content, "head branch was modified"));
    CHECK(has(r.content, "verdict: failing"));
    CHECK(f.gh.count("--admin") == 1);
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
