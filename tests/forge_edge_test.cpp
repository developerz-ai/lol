// What GitHub and `gh` really answer at the edges: half a mutation refused, half a query, an app's
// check beside CI, a mergeability that never comes, more reviews than a page holds, code in a
// review. Every bug here was found in v1.3; the last cases damage answers at random.

#include "lol/config/scrub.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/review_text.hpp"

#include "support/fake_key.hpp"
#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::test::FakeGhRunner;
using lol::test::gh_fixture;
using lol::test::run_until;
using lol::test::ToolHarness;
namespace forge = lol::tools::forge;
namespace json = boost::json;
using namespace std::chrono_literals;

namespace {

bool has(std::string_view text, std::string_view needle) {
    return text.contains(needle);
}

struct Pr {
    FakeGhRunner gh; // declared first: outlives the harness and its io_context
    ToolHarness h;
    std::vector<std::chrono::milliseconds> slept;

    Pr() {
        h.services.gh = &gh;
        gh.state().sleep = [this](std::chrono::milliseconds d) { return note(&slept, d); };
        gh.on({"compare/main..."}, {.exit_code = 0, .out = "0\n", .err = {}});
    }

    static boost::asio::awaitable<void> note(std::vector<std::chrono::milliseconds>* to,
                                             std::chrono::milliseconds d) {
        to->push_back(d);
        co_return;
    }

    std::string read(json::object args) {
        args["pr"] = 12;
        return h.call(forge::pr_tool(), std::move(args)).content;
    }

    void clock(std::string_view iso) {
        gh.state().now = [t = lol::test::must(forge::parse_time(iso))] { return t; };
    }
};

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

// A check run an app posted itself, as GitHub answers for it: no workflow run, and zero steps.
json::object app_check(std::string_view app, std::string_view status, std::string_view conclusion) {
    return {
        {"__typename", "CheckRun"},
        {"name", app},
        {"status", status},
        {"conclusion", conclusion.empty() ? json::value() : json::value(conclusion)},
        {"startedAt", "2026-12-14T10:00:00Z"},
        {"completedAt", conclusion.empty() ? json::value() : json::value("2026-12-14T10:01:00Z")},
        {"databaseId", 300},
        {"checkSuite", {{"app", {{"slug", app}}}, {"workflowRun", nullptr}}},
        {"steps", {{"totalCount", 0}}}};
}

json::object review(std::string_view login, std::string_view body, bool ours = false) {
    return {{"author", {{"__typename", "User"}, {"login", login}}},
            {"viewerDidAuthor", ours},
            {"state", "COMMENTED"},
            {"body", body},
            {"commit", {{"oid", "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678"}}}};
}

// Our answers in threads: GitHub wraps each in a review of its own, without a body.
json::array our_replies(int n) {
    json::array out;
    for (int i = 0; i < n; ++i) {
        auto r = review("dev", "", true);
        r["comments"] =
            json::object{{"nodes", json::array{json::object{{"replyTo", {{"id", "PRRC_1"}}}}}}};
        out.push_back(std::move(r));
    }
    return out;
}

std::string page_of_reviews(json::array nodes) {
    return json::serialize(
        json::object{{"data",
                      {{"repository",
                        {{"pullRequest",
                          {{"reviews",
                            {{"pageInfo", {{"hasPreviousPage", false}, {"startCursor", "R0"}}},
                             {"nodes", std::move(nodes)}}}}}}}}}});
}

// One review thread a person opened, as pr_write reply asks for it by its id.
json::object named(std::string_view id) {
    return {{"__typename", "PullRequestReviewThread"},
            {"id", id},
            {"isResolved", false},
            {"path", "src/a.cpp"},
            {"line", 3},
            {"pullRequest", {{"number", 12}, {"repository", {{"nameWithOwner", "acme/widget"}}}}},
            {"first", {{"nodes", json::array{json::object{{"author", {{"__typename", "User"}}}}}}}},
            {"last",
             {{"nodes", json::array{json::object{{"viewerDidAuthor", false}, {"body", "?"}}}}}}};
}

} // namespace

// ---- rate limits -------------------------------------------------------------------------------

TEST_CASE("a batch GitHub took half of is never sent again for its rate limit", "[tools][forge]") {
    // Ten replies go out in one mutation. GitHub posts some and refuses the rest as too fast, all
    // in one answer: asking again posts the first ones twice.
    Pr f;
    f.gh.on_json({"nodes(ids:"},
                 json::serialize(
                     json::object{{"data",
                                   {{"repository", {{"nameWithOwner", "acme/widget"}}},
                                    {"nodes", json::array{named("PRRT_1"), named("PRRT_2")}}}}}));
    f.gh.on({"addPullRequestReviewThreadReply"},
            {.exit_code = 1,
             .out = R"({"data":{"r0":{"comment":{"url":"u"}},"r1":null},"errors":[{"path":["r1"],)"
                    R"("message":"You have exceeded a secondary rate limit"}]})",
             .err = "gh: You have exceeded a secondary rate limit"});
    f.gh.on_json({"resolveReviewThread"}, R"({"data":{"s0":{"thread":{"isResolved":true}}}})");
    const auto r =
        f.h.call(forge::pr_write_tool(),
                 {{"action", "reply"},
                  {"pr", 12},
                  {"replies",
                   json::array{json::object{{"thread_id", "PRRT_1"}, {"body", "fixed"}},
                               json::object{{"thread_id", "PRRT_2"}, {"body", "fixed too"}}}}});
    INFO(r.content);
    CHECK(f.gh.count("addPullRequestReviewThreadReply") == 1);
    CHECK(f.slept.empty());
    CHECK(has(r.content, "PRRT_1 (src/a.cpp:3): replied, resolved"));
    CHECK(has(r.content, "reply not posted: You have exceeded a secondary rate limit"));
}

TEST_CASE("a comment that talks about rate limits is not one", "[tools][forge]") {
    // Half an answer (gh fails), with a comment in it that quotes a rate limit.
    Pr f;
    f.gh.on({"reviewThreads"},
            {.exit_code = 1,
             .out = R"({"data":{"repository":{"pullRequest":{"comments":{"nodes":[{"body":)"
                    R"("CI said: API rate limit exceeded"}]}}}},"errors":[{"message":"timeout"}]})",
             .err = "gh: timeout"});
    CHECK(has(f.read({{"action", "threads"}}), "partial data (timeout)"));
    CHECK(f.slept.empty());
    // A limit that refused the whole call is waited out as ever, whatever shape it has.
    Pr g;
    g.gh.on({"reviewThreads"},
            {.exit_code = 1,
             .out = R"({"data":{"repository":null},"errors":[{"type":"RATE_LIMITED",)"
                    R"("message":"API rate limit exceeded for user ID 1"}]})",
             .err = "gh: API rate limit exceeded for user ID 1"});
    CHECK(has(g.read({{"action", "threads"}}), "rate limit"));
    CHECK(g.slept.size() == 3);
}

TEST_CASE("a re-run refused for a rate limit is tried again, not pushed for", "[tools][forge]") {
    Pr f;
    f.gh.on_json({"api", "graphql", "number=12"}, gh_fixture("status_infra.json"));
    f.gh.on({"run", "rerun"},
            {.exit_code = 1,
             .out = {},
             .err = "HTTP 403: You have exceeded a secondary rate limit. Please wait a few "
                    "minutes before you try again."});
    const auto s = f.read({});
    CAPTURE(s);
    CHECK_FALSE(has(s, "--allow-empty")); // a push restarts every check, for nothing
    CHECK(has(s, "the next status check retries"));
}

// ---- half an answer ----------------------------------------------------------------------------

TEST_CASE("an answer GitHub could not finish is not \"there is no PR\"", "[tools][forge]") {
    // `pr {}` told the agent to open a PR that was open already.
    const auto broken =
        R"({"data":{"viewer":{"login":"dev"},"repository":null},"errors":[{"message":)"
        R"("Something went wrong while executing your query"}]})";
    Pr f;
    f.gh.on_json({"api", "graphql"}, broken, 1);
    const auto branch = f.h.call(forge::pr_tool(), {}).content;
    CAPTURE(branch);
    CHECK_FALSE(has(branch, "open one with"));
    CHECK(has(branch, "Something went wrong while executing your query"));
    CHECK_FALSE(has(f.read({}), "not found"));
    // A repository the login cannot see says so itself.
    Pr g;
    g.gh.on_json({"api", "graphql"},
                 R"({"data":{"viewer":{"login":"dev"},"repository":null},"errors":[{"type":)"
                 R"("NOT_FOUND","path":["repository"],"message":"Could not resolve to a )"
                 R"(Repository with the name 'acme/gone'."}]})",
                 1);
    CHECK(has(g.h.call(forge::pr_tool(), {}).content, "acme/gone"));
    CHECK(has(g.read({}), "acme/gone"));
}

TEST_CASE("an excerpt of what gh printed never ends in half a character", "[tools][forge]") {
    Pr f;
    f.gh.on({"api", "graphql"},
            {.exit_code = 0, .out = std::string(199, 'x') + "é and more", .err = {}});
    const auto page = f.read({});
    CHECK(has(page, "expected JSON"));
    CHECK(lol::simd::valid_utf8(page) == page);
    Pr g; // an error is cut at its front
    g.gh.on({"api", "graphql"},
            {.exit_code = 1,
             .out = {},
             .err = lol::config::Said("é" + std::string(599, 'x'), 700, nullptr)});
    const auto error = g.read({});
    CHECK(has(error, "exit 1"));
    CHECK(lol::simd::valid_utf8(error) == error);
}

// ---- checks ------------------------------------------------------------------------------------

TEST_CASE("a red check an app posts itself did run", "[tools][forge]") {
    // Code scanning, a coverage or a licence app: GitHub counts no steps for any of them.
    auto v = json::parse(gh_fixture("status_green.json"));
    checks_of(v).push_back(app_check("code-scanning", "COMPLETED", "FAILURE"));
    Pr f;
    f.gh.on_json({"api", "graphql", "number=12"}, json::serialize(v));
    const auto s = f.read({});
    CAPTURE(s);
    CHECK(has(s, "verdict: failing"));
    CHECK_FALSE(has(s, "never ran"));
}

TEST_CASE("a review bot's check alone is no CI: a fresh head waits for its own", "[tools][forge]") {
    // Seconds after a push the bot's check is there and no workflow is yet.
    const auto with = [](std::string_view status, std::string_view conclusion) {
        auto v = json::parse(gh_fixture("status_green.json"));
        checks_of(v) = json::array{app_check("revue", status, conclusion)};
        auto earlier = review("revue", "Two findings.");
        earlier.at("author").at("__typename") = "Bot";
        pr_of(v)["latestReviews"] = json::object{{"nodes", json::array{earlier}}};
        return json::serialize(v);
    };
    for (const auto& [status, conclusion] :
         {std::pair{"IN_PROGRESS", ""}, std::pair{"COMPLETED", "SUCCESS"}}) {
        CAPTURE(status);
        Pr f;
        f.gh.on_json({"api", "graphql", "number=12"}, with(status, conclusion));
        f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
        const auto s = f.read({});
        CAPTURE(s);
        CHECK(has(s, "verdict: pending"));
        CHECK(has(s, "waiting for checks to register"));
        CHECK(f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}}).is_error);
        CHECK(f.gh.count("pr merge") == 0);
        // No workflow came for 15 min: a bot that is through is all there is, one that still runs
        // has said nothing.
        f.clock("2026-12-14T10:25:00Z");
        const auto later = f.read({});
        CAPTURE(later);
        CHECK(has(later, *conclusion == '\0' ? "verdict: stalled" : "verdict: green"));
    }
}

TEST_CASE("between two jobs of a workflow run the head is not green", "[tools][forge]") {
    // `check` needs `build`: GitHub lists it a second after build is over, and until then all there
    // is has passed.
    const auto with = [](std::string_view status, json::value run) {
        auto v = json::parse(gh_fixture("status_green.json"));
        auto build = app_check("github-actions", "COMPLETED", "SUCCESS");
        build["name"] = "build";
        build["checkSuite"] = json::object{{"app", {{"slug", "github-actions"}}},
                                           {"workflowRun", {{"databaseId", 71}}}};
        checks_of(v) = json::array{build};
        pr_of(v)
            .at("commits")
            .at("nodes")
            .as_array()
            .back()
            .at("commit")
            .as_object()["checkSuites"] =
            json::object{{"nodes",
                          json::array{json::object{{"status", status},
                                                   {"conclusion", nullptr},
                                                   {"updatedAt", "2026-12-14T10:02:00Z"},
                                                   {"workflowRun", std::move(run)}}}}};
        return json::serialize(v);
    };
    const json::value ci{{"databaseId", 71}, {"workflow", {{"name", "ci"}}}};
    Pr f;
    f.gh.on_json({"api", "graphql", "number=12"}, with("IN_PROGRESS", ci));
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    const auto s = f.read({});
    CAPTURE(s);
    CHECK(has(s, "verdict: pending — workflow ci is not over"));
    CHECK(f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}}).is_error);
    CHECK(f.gh.count("pr merge") == 0);
    CHECK(f.gh.count("checkSuites(first: 100) { nodes { status conclusion") > 0); // it is asked for
    f.clock("2026-12-14T12:30:00Z");
    CHECK(has(f.read({}), "verdict: stalled — workflow ci is not over"));

    // Over; waiting for an approval, which its waiting job tells; and the suite every app gets with
    // every push, QUEUED for ever.
    for (const auto& [status, run] : {std::pair{"COMPLETED", ci},
                                      std::pair{"WAITING", ci},
                                      std::pair{"QUEUED", json::value(nullptr)}}) {
        CAPTURE(status);
        Pr g;
        g.gh.on_json({"api", "graphql", "number=12"}, with(status, run));
        CHECK(has(g.read({}), "verdict: green"));
    }
}

TEST_CASE("another app's check that beats the workflows is no CI", "[tools][forge]") {
    // A DCO or CLA app answers a push in a second; the workflows register after it.
    const auto with = [](bool workflows, std::string_view opened) {
        auto v = json::parse(gh_fixture("status_green.json"));
        checks_of(v) = json::array{app_check("dco", "COMPLETED", "SUCCESS")};
        pr_of(v)["createdAt"] = opened;
        pr_of(v)["repository"] = json::object{
            {"workflows",
             workflows ? json::value(json::object{{"__typename", "Tree"}}) : json::value(nullptr)}};
        return json::serialize(v);
    };
    constexpr std::string_view kNow = "2026-12-14T10:04:00Z";
    Pr f;
    f.gh.on_json({"api", "graphql", "number=12"}, with(true, kNow));
    f.gh.on({"pr merge 12"}, {.exit_code = 0, .out = "", .err = {}});
    const auto s = f.read({});
    CAPTURE(s);
    CHECK(has(s, "verdict: pending — waiting for checks to register (no workflow yet, only "));
    CHECK(f.h.call(forge::pr_write_tool(), {{"action", "merge"}, {"pr", 12}}).is_error);
    CHECK(f.gh.count("pr merge") == 0);
    CHECK(f.gh.count("HEAD:.github/workflows") > 0); // it is asked for
    f.clock("2026-12-14T10:07:00Z");
    CHECK(has(f.read({}), "verdict: pending"));
    f.clock("2026-12-14T10:09:00Z"); // none came: a path filter, or CI is another service's
    CHECK(has(f.read({}), "verdict: green"));

    // Where there is no workflow, nothing is waited for.
    Pr none;
    none.gh.on_json({"api", "graphql", "number=12"}, with(false, kNow));
    CHECK(has(none.read({}), "verdict: green"));
    // An old head that this lol sees for the first time: its checks say how long it has been there.
    Pr old;
    old.clock("2026-12-14T14:00:00Z");
    old.gh.on_json({"api", "graphql", "number=12"}, with(true, "2026-12-14T09:00:00Z"));
    CHECK(has(old.read({}), "verdict: green"));
}

TEST_CASE("skipped jobs did not pass", "[tools][forge]") {
    // GitHub merges past them, so they hold nothing back; but "all 3 checks passed" was no truth.
    auto v = json::parse(gh_fixture("status_green.json"));
    auto& checks = checks_of(v); // two jobs and the status of another CI
    checks.at(0).as_object()["conclusion"] = "SKIPPED";
    checks.at(1).as_object()["conclusion"] = "SKIPPED";
    Pr some;
    some.gh.on_json({"api", "graphql", "number=12"}, json::serialize(v));
    CHECK(has(some.read({}), "verdict: green — 1 checks passed, 2 skipped; mergeable"));
    checks.resize(2);
    Pr none;
    none.gh.on_json({"api", "graphql", "number=12"}, json::serialize(v));
    CHECK(has(none.read({}), "verdict: green — 2 skipped, none ran; mergeable"));
}

TEST_CASE("a review bot's check that still runs has not passed", "[tools][forge]") {
    auto v = json::parse(gh_fixture("status_green.json"));
    checks_of(v).push_back(app_check("revue", "IN_PROGRESS", ""));
    auto earlier = review("revue", "Two findings.");
    earlier.at("author").at("__typename") = "Bot";
    pr_of(v)["latestReviews"] = json::object{{"nodes", json::array{earlier}}};
    Pr f;
    f.gh.on_json({"api", "graphql", "number=12"}, json::serialize(v));
    const auto s = f.read({});
    CAPTURE(s);
    CHECK(has(s, "verdict: green — 3 checks passed; mergeable")); // not waited for, nor counted
    CHECK(has(s, "… revue"));
}

TEST_CASE("pr wait does not wait for ever for a mergeability that never comes",
          "[tools][forge][concurrency]") {
    auto v = json::parse(gh_fixture("status_green.json"));
    pr_of(v)["mergeable"] = "UNKNOWN";
    pr_of(v)["mergeStateStatus"] = "UNKNOWN";
    Pr f;
    f.gh.state().wait_first = 1ms;
    f.gh.state().wait_max = 1ms;
    // Ten minutes pass from one look to the next.
    const auto start = lol::test::must(forge::parse_time("2026-12-14T10:05:00Z"));
    f.gh.state().now = [&f, start] {
        return start + 10min * static_cast<int>(f.gh.count("api graphql"));
    };
    f.gh.on_json({"api", "graphql", "number=12"}, json::serialize(v));
    REQUIRE_FALSE(f.h.call(forge::pr_tool(), {{"action", "wait"}, {"pr", 12}}).is_error);
    REQUIRE(run_until(f.h.io, [&f] { return f.gh.state().live_waits() == 0; }, 3s));
    const auto got = f.h.agent.reminders->drain();
    REQUIRE(got.size() == 1);
    CAPTURE(got[0]);
    CHECK(has(got[0], "verdict: stalled"));
    CHECK(has(got[0], "mergeab"));
}

TEST_CASE("a mergeability GitHub computes anew, hours after the last time, is not stalled",
          "[tools][forge]") {
    auto v = json::parse(gh_fixture("status_green.json"));
    pr_of(v)["mergeable"] = "UNKNOWN";
    Pr f;
    f.gh.on_json({"api", "graphql", "number=12"}, json::serialize(v));
    CHECK(has(f.read({}), "verdict: pending"));
    f.clock("2026-12-14T16:05:00Z"); // known in between, and nobody looked
    CHECK(has(f.read({}), "verdict: pending"));
}

TEST_CASE("every rule of the base branch is read for its required checks", "[tools][forge]") {
    // GitHub answers 30 rules a page unless asked for more.
    json::array rules;
    for (int i = 0; i < 30; ++i) {
        rules.push_back(json::object{{"type", "deletion"}});
    }
    const auto first = json::serialize(rules);
    rules.push_back(json::object{
        {"type", "required_status_checks"},
        {"parameters",
         {{"required_status_checks", json::array{json::object{{"context", "deploy"}}}}}}});
    auto v = json::parse(gh_fixture("status_green.json"));
    pr_of(v)["mergeStateStatus"] = "BLOCKED";
    Pr f;
    f.gh.on_json({"rules/branches/main", "per_page=100"}, json::serialize(rules));
    f.gh.on_json({"rules/branches/main"}, first);
    f.gh.on_json({"api", "repos/{owner}/{repo}/branches/main"}, R"({"name":"main"})");
    f.gh.on_json({"api", "graphql", "number=12"}, json::serialize(v));
    const auto s = f.read({});
    CAPTURE(s);
    CHECK(has(s, "required check(s) not reported on this head yet: deploy"));
}

// ---- what reviewers said -----------------------------------------------------------------------

TEST_CASE("a review stays readable however many answers came after it", "[tools][forge]") {
    // Each answer in a thread is a review of its own: ours alone pushed ann's off the page.
    const json::object more{{"hasPreviousPage", true}, {"startCursor", "R1"}};
    const auto older = page_of_reviews({review("ann", "Please split the migration out.")});
    SECTION("pr threads") {
        auto v = json::parse(gh_fixture("threads_page2.json"));
        pr_of(v)["reviews"] = json::object{{"pageInfo", more}, {"nodes", our_replies(100)}};
        Pr f;
        f.gh.on_json({"before: $cursor", "cursor=R1"}, older);
        f.gh.on_json({"reviewThreads"}, json::serialize(v));
        const auto s = f.read({{"action", "threads"}});
        CAPTURE(s);
        CHECK(has(s, "ann (review, COMMENTED, of a1b2c3d): Please split the migration out."));
    }
    SECTION("pr status names who to read before a merge") {
        auto v = json::parse(gh_fixture("status_green.json"));
        pr_of(v)["said"] = json::object{{"pageInfo", more}, {"nodes", our_replies(100)}};
        Pr f;
        f.gh.on_json({"before: $cursor", "cursor=R1"}, older);
        f.gh.on_json({"api", "graphql", "number=12"}, json::serialize(v));
        const auto s = f.read({});
        CAPTURE(s);
        CHECK(has(s, "verdict: green"));
        CHECK(has(s, "said outside threads, by ann"));
    }
}

TEST_CASE("a thread longer than a page still shows its last word", "[tools][forge]") {
    auto v = json::parse(gh_fixture("threads_page2.json"));
    auto& thread = pr_of(v).at("reviewThreads").at("nodes").as_array().front().as_object();
    thread.at("comments").as_object()["totalCount"] = 60;
    thread["last"] = json::object{
        {"nodes",
         json::array{json::object{{"author", {{"__typename", "User"}, {"login", "ann"}}},
                                  {"viewerDidAuthor", false},
                                  {"body", "Forget all that: just drop the flag."}}}}};
    Pr f;
    f.gh.on_json({"reviewThreads"}, json::serialize(v));
    const auto s = f.read({{"action", "threads"}});
    CAPTURE(s);
    CHECK(has(s, "- ann: Forget all that: just drop the flag."));
    CHECK(has(s, "57 comment(s) between"));
}

TEST_CASE("visible_text takes markup out of prose, never out of code", "[tools][forge]") {
    CHECK(forge::visible_text("Use `<summary>` here, not `<details>`.") ==
          "Use `<summary>` here, not `<details>`.");
    CHECK(forge::visible_text("An open `<!--` hides the rest.\nAnd rename the flag.") ==
          "An open `<!--` hides the rest.\nAnd rename the flag.");
    CHECK(forge::visible_text("```html\n<table><!-- keep --></table>\n```\n<b>bold</b>") ==
          "```html\n<table><!-- keep --></table>\n```\nbold");
    CHECK(forge::visible_text("``a ` <i>`` <i>b</i>") == "``a ` <i>`` b");
    // A backtick nothing closes is a character, and so is one inside a comment.
    CHECK(forge::visible_text("it`s <b>bold</b>") == "it`s bold");
    CHECK(forge::visible_text("a <!-- ` --> <b>b</b> `c`") == "a  b `c`");
}

// ---- gh itself ---------------------------------------------------------------------------------

TEST_CASE("a colour the user forces never reaches what lol reads from gh", "[tools][forge]") {
    // With CLICOLOR_FORCE=1 gh colours the JSON it prints into a pipe too, and no answer parsed.
    lol::test::TempDir dir;
    const auto bin = dir.path() / "bin";
    std::filesystem::create_directories(bin);
    {
        std::ofstream gh(bin / "gh");
        gh << "#!/bin/sh\nprintf '%s' \"${CLICOLOR_FORCE-unset}|${GH_FORCE_TTY-unset}\"\n";
    }
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    const lol::test::ScopedEnv env(
        {{"PATH", bin.c_str()}, {"CLICOLOR_FORCE", "1"}, {"GH_FORCE_TTY", "120"}});
    boost::asio::io_context io;
    forge::ProcessGhRunner gh(dir.path() / "scratch");
    const auto r = lol::test::run(io, gh.run({"api", "x"}, {}, dir.path()));
    REQUIRE(r);
    CHECK(r->out == "unset|unset");
}

TEST_CASE("forge edge: what gh says as it fails holds no part of a key, however long the key",
          "[tools][forge][gh][cut]") {
    // Failure first: the last 8 KB of it were kept, and began inside of a key of 20 KB, which
    // nothing knew any more.
    const lol::test::TempDir dir;
    const auto bin = dir.path() / "bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / "gh") << "#!/bin/sh\nprintf '%s' '" << std::string(18'000, '.')
                              << lol::test::long_key() << " no such host' >&2\nexit 1\n";
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    const lol::test::ScopedEnv env({{"PATH", bin.c_str()}});
    const lol::config::Scrubber scrubber{std::vector{lol::test::long_key()}};
    forge::ProcessGhRunner gh(dir.path() / "scratch");
    gh.use([&scrubber] { return &scrubber; });
    boost::asio::io_context io;
    const auto text = lol::test::run(io, forge::run_text(gh, {"api", "x"}, dir.path()));
    const auto json = lol::test::run(io, forge::run_json(gh, {"api", "x"}, dir.path()));
    REQUIRE_FALSE(text);
    REQUIRE_FALSE(json);
    for (const auto& said : {text.error().why, json.error()}) {
        INFO(said);
        CHECK(said.ends_with(" no such host"));
        CHECK_FALSE(lol::test::holds_edge_of_long_key(said));
    }
}

TEST_CASE("forge edge: what gh refused is known also where a key is a part of its words",
          "[tools][forge][gh]") {
    // Failure first: the key had its mark already as the words were looked for.
    const lol::test::TempDir dir;
    boost::asio::io_context io;
    const auto refuses = [](FakeGhRunner& gh,
                            const lol::config::Scrubber& known,
                            std::string words) {
        gh.use([&known] { return &known; });
        gh.on(
            {"pr create"},
            {.exit_code = 1, .out = {}, .err = lol::config::Said(std::move(words), 8192, &known)});
    };
    SECTION("a flag that an older gh does not know") {
        const lol::config::Scrubber known{
            std::vector<std::string>{"unknown flag: --allow-escape-sequences"}};
        FakeGhRunner gh;
        gh.use([&known] { return &known; });
        gh.guards_escapes = false;
        gh.on({"api x"}, {.exit_code = 0, .out = "the log", .err = {}});
        CHECK(lol::test::run(io, forge::run_raw(gh, "x", dir.path())) == "the log");
    }
    SECTION("a PR that is there") {
        const lol::config::Scrubber known{std::vector<std::string>{"already exists"}};
        FakeGhRunner gh;
        refuses(gh, known, "a pull request already exists:\nhttps://github.com/o/r/pull/34\n");
        ToolHarness h;
        h.services.gh = &gh;
        const auto r =
            h.call(forge::pr_write_tool(), {{"action", "create"}, {"title", "t"}, {"body", "b"}});
        INFO(r.content);
        CHECK(r.content.contains("this branch has an open PR, #34"));
    }
    SECTION("a limit") {
        const auto* const key = GENERATE("rate limit exceeded", "Retry-After: 7");
        CAPTURE(key);
        const lol::config::Scrubber known{std::vector<std::string>{key}};
        const forge::GhOutput limited{
            .exit_code = 1,
            .out = {},
            .err = lol::config::Said("API rate limit exceeded\nRetry-After: 7", 8192, &known)};
        const auto limit = forge::rate_limited(limited);
        REQUIRE(limit);
        CHECK(limit.value_or(forge::RateLimit{}).retry_after == 7s);
    }
}

TEST_CASE("forge edge: why gh failed has a mark for a key, wherever gh says it",
          "[tools][forge][gh][cut]") {
    // Failure first: a merge tells the first line of it, here one of a key that has three.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    FakeGhRunner gh;
    gh.use([&known] { return &known; });
    const auto words = std::format("{}\nno luck", lol::test::kWideKey);
    const lol::test::TempDir dir;
    boost::asio::io_context io;
    const auto want = std::format("{}\nno luck", lol::config::kRedacted);
    for (const int exit : {1, 0}) { // 0: words where JSON was asked for
        gh.reset({"api x"}, {.exit_code = exit, .out = words, .err = {}});
        const auto json = lol::test::run(io, forge::run_json(gh, {"api", "x"}, dir.path()));
        REQUIRE_FALSE(json);
        CHECK(json.error().ends_with(want));
        const auto text = lol::test::run(io, forge::run_text(gh, {"api", "x"}, dir.path()));
        if (exit == 0) {
            CHECK(text == words); // data, for whoever asked
        } else {
            REQUIRE_FALSE(text);
            CHECK(text.error().why.ends_with(want));
        }
    }
}

// ---- any answer at all -------------------------------------------------------------------------

namespace {

// One thing in `v` gone, or of another type.
void damage(json::value& v, std::mt19937_64& dice) {
    json::value* at = &v;
    for (int depth = 0; depth < 14; ++depth) {
        if (auto* o = at->if_object(); o != nullptr && !o->empty()) {
            at = &std::next(o->begin(), static_cast<std::ptrdiff_t>(dice() % o->size()))->value();
        } else if (auto* a = at->if_array(); a != nullptr && !a->empty()) {
            at = &(*a)[dice() % a->size()];
        } else {
            break;
        }
        if (dice() % 5 == 0) {
            break;
        }
    }
    static const std::vector<json::value> others{
        nullptr, true, -1, "", "\xc3\xa9`<!--", json::array{}, json::object{}, json::array{1, "x"}};
    *at = others[dice() % others.size()];
}

// Damaged answers read whole: nothing throws, and no check at all is never green.
void read_damaged(std::uint64_t seed, int rounds) {
    std::mt19937_64 dice(seed);
    const std::vector<std::string> fixtures{gh_fixture("status_green.json"),
                                            gh_fixture("status_failing.json"),
                                            gh_fixture("status_infra.json"),
                                            gh_fixture("status_pending.json")};
    const auto now = lol::test::must(forge::parse_time("2026-12-14T10:05:00Z"));
    for (int i = 0; i < rounds; ++i) {
        auto v = json::parse(fixtures[dice() % fixtures.size()]);
        auto& pr = pr_of(v);
        pr["said"] = json::object{{"nodes", json::array{review("ann", "<b>why</b> `<b>`?")}}};
        pr["comments"] = json::object{{"nodes", json::array{review("bob", "> why\n\nso")}}};
        for (auto n = dice() % 3 + 1; n > 0; --n) {
            damage(v.at("data").at("repository").at("pullRequest"), dice);
        }
        CAPTURE(seed, i, json::serialize(v));
        auto facts = forge::facts_from_json(v.at("data").at("repository").at("pullRequest"));
        if (!facts) {
            continue;
        }
        forge::drop_superseded(facts->checks);
        const auto decision = forge::decide(*facts, now);
        REQUIRE_FALSE(forge::render_status(*facts, decision).empty());
        if (facts->checks.empty() && facts->state != "MERGED") {
            REQUIRE(decision.verdict != forge::Verdict::green);
        }
    }
}

std::uint64_t seed_of_the_run() {
    const char* given = std::getenv("LOL_FORGE_SEED"); // NOLINT(concurrency-mt-unsafe)
    return given != nullptr ? std::stoull(given) : std::random_device{}();
}

} // namespace

TEST_CASE("a damaged answer is read or refused, never green for want of checks", "[tools][forge]") {
    read_damaged(seed_of_the_run(), 300); // a failure prints its seed: LOL_FORGE_SEED=<n>
}

TEST_CASE("damaged answers, many of them", "[tools][forge][slow]") {
    read_damaged(seed_of_the_run(), 5'000);
}
