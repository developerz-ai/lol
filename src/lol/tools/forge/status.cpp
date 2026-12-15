// pr_status (contracts § 3b): the PR in one block, from one GraphQL call (more calls only past 100
// review threads).

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <format>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

// One check context, as both the status query and the context pager read it.
constexpr std::string_view kContextFields = R"(
      __typename
      ... on CheckRun {
        name status conclusion startedAt completedAt databaseId
        checkSuite { app { slug } workflowRun { databaseId } }
        steps(first: 1) { totalCount }
        annotations(first: 5) { nodes { message } }
      }
      ... on StatusContext { context state createdAt })";

// The latest review of each reviewer, with the apps that ran checks on the commit it reviewed
// (every workflow run is a suite of its own, so a commit easily has dozens).
constexpr std::string_view kReviewsFragment = R"(
fragment reviews on PullRequest {
  latestReviews(first: 50) { nodes {
    author { __typename login }
    commit { oid checkSuites(first: 100) { nodes { app { slug } checkRuns { totalCount } } } }
  } }
})";

// The repo's recent merged PRs: which review bot usually takes part (verdict.hpp, Reviewer).
// GitHub cannot order by merge time, but a merge is an update, so the pages go by last update until
// no unseen PR can have merged later (recent_merged).
constexpr std::string_view kRecentMerged =
    "recent: pullRequests(states: MERGED, first: 10, after: $cursor, orderBy: {field: UPDATED_AT, "
    "direction: DESC}) { pageInfo { hasNextPage endCursor } nodes { mergedAt updatedAt headRefOid "
    "...reviews } }";

// Past this many pages (a bulk edit touched every old PR) the PRs seen so far are the sample: no
// verdict at all until those edits age would be worse than a slightly older history.
constexpr int kMaxRecentPages = 5;

constexpr int kMaxContextPages = 20; // 2000 checks: past this a server is minting cursors forever

std::string status_fragment() {
    return std::format(R"(
fragment pr on PullRequest {{
  number url state createdAt headRefOid mergeable mergeStateStatus reviewDecision isDraft ...reviews
  reviewThreads(first: 100) {{ pageInfo {{ hasNextPage }} nodes {{ isResolved }} }}
  commits(last: 1) {{ nodes {{ commit {{
    committedDate
    statusCheckRollup {{ contexts(first: 100) {{ pageInfo {{ hasNextPage endCursor }} nodes {{{}
    }} }} }}
  }} }} }}
}})",
                       kContextFields);
}

std::string contexts_query() {
    return std::format(
        "query($owner: String!, $name: String!, $number: Int!, $cursor: String) {{ "
        "repository(owner: $owner, name: $name) {{ pullRequest(number: $number) {{ commits(last: "
        "1) {{ nodes {{ commit {{ oid statusCheckRollup {{ contexts(first: 100, after: $cursor) {{ "
        "pageInfo {{ hasNextPage endCursor }} nodes {{{} }} }} }} }} }} }} }} }} }}",
        kContextFields);
}

// The check contexts past the first page, appended to facts.checks; the head must not move
// between pages (a mixed list would judge two commits as one).
asio::awaitable<std::expected<void, std::string>>
page_contexts(GhRunner& gh, PrFacts& facts, const std::filesystem::path& cwd) {
    std::set<std::string> cursors;
    for (int page = 0; facts.checks_incomplete; ++page) {
        if (page == kMaxContextPages || facts.checks_cursor.empty() ||
            !cursors.insert(facts.checks_cursor).second) {
            co_return std::unexpected(std::format(
                "PR #{}: the check list did not page to its end; no verdict from part of it",
                facts.number));
        }
        std::vector<std::string> argv{"api",
                                      "graphql",
                                      "-F",
                                      "owner={owner}",
                                      "-F",
                                      "name={repo}",
                                      "-F",
                                      std::format("number={}", facts.number),
                                      "-f",
                                      "cursor=" + facts.checks_cursor,
                                      "-f",
                                      "query=" + contexts_query()};
        auto v = co_await run_json(gh, std::move(argv), cwd);
        if (!v) {
            co_return std::unexpected(v.error());
        }
        const auto* commits = at(*v, {"data", "repository", "pullRequest", "commits", "nodes"});
        if (commits == nullptr || !commits->is_array() || commits->as_array().empty()) {
            co_return std::unexpected(std::string("the check page has no head commit"));
        }
        const auto& commit = commits->as_array().back();
        if (str_at(commit, {"commit", "oid"}) != facts.head_sha) {
            co_return std::unexpected(
                std::string("the head moved while its checks were read; try again"));
        }
        const auto* rollup = at(commit, {"commit", "statusCheckRollup", "contexts"});
        const auto* nodes = rollup != nullptr ? at(*rollup, {"nodes"}) : nullptr;
        const auto* more = rollup != nullptr ? at(*rollup, {"pageInfo", "hasNextPage"}) : nullptr;
        if (nodes == nullptr || !nodes->is_array() || more == nullptr || !more->is_bool()) {
            co_return std::unexpected(std::string("the check page is incomplete"));
        }
        for (const auto& node : nodes->as_array()) {
            facts.checks.push_back(check_from_json(node));
        }
        facts.checks_incomplete = more->as_bool();
        facts.checks_cursor = str_at(*rollup, {"pageInfo", "endCursor"});
    }
    co_return std::expected<void, std::string>{};
}

// True when the kHistory PRs merged last are surely among `prs` (by last update, newest first): an
// unseen one was updated, so merged, no later than the last one here.
bool holds_last_merged(const json::array& prs) {
    std::vector<std::string> merged; // ISO times sort as text
    merged.reserve(prs.size());
    for (const auto& pr : prs) {
        merged.push_back(str_at(pr, {"mergedAt"}));
    }
    std::ranges::sort(merged, std::ranges::greater{});
    return merged.size() >= kHistory && merged[kHistory - 1] >= str_at(prs.back(), {"updatedAt"});
}

// The merged PRs to judge the repo's review habits by; `first` is the page the status query read.
asio::awaitable<std::expected<json::value, std::string>>
recent_merged(GhRunner& gh, json::value first, const std::filesystem::path& cwd) {
    json::array prs;
    auto recent = std::move(first);
    for (int page = 1;; ++page) {
        const auto* nodes = at(recent, {"nodes"});
        if (nodes == nullptr || !nodes->is_array()) {
            co_return std::unexpected(std::string("the response has no list of merged PRs"));
        }
        prs.insert(prs.end(), nodes->as_array().begin(), nodes->as_array().end());
        const auto* more = at(recent, {"pageInfo", "hasNextPage"});
        if (more == nullptr || !more->is_bool() || !more->as_bool() || page == kMaxRecentPages ||
            holds_last_merged(prs)) {
            co_return json::value(std::move(prs));
        }
        std::vector<std::string> argv{
            "api",
            "graphql",
            "-F",
            "owner={owner}",
            "-F",
            "name={repo}",
            "-f",
            "cursor=" + str_at(recent, {"pageInfo", "endCursor"}),
            "-f",
            std::format("query=query($owner: String!, $name: String!, $cursor: String) {{ "
                        "repository(owner: $owner, name: $name) {{ {} }} }}{}",
                        kRecentMerged,
                        kReviewsFragment)};
        auto v = co_await run_json(gh, std::move(argv), cwd);
        if (!v) {
            co_return std::unexpected(v.error());
        }
        const auto* next = at(*v, {"data", "repository", "recent"});
        recent = next != nullptr ? *next : json::value();
    }
}

} // namespace

std::string status_query(bool by_branch) {
    if (by_branch) {
        return std::format(
            "query($owner: String!, $name: String!, $branch: String!, $cursor: String) {{ "
            "repository(owner: $owner, "
            "name: $name) {{ pullRequests(headRefName: $branch, first: 1, orderBy: {{field: "
            "CREATED_AT, direction: DESC}}) {{ nodes {{ ...pr }} }} {} }} }}{}{}",
            kRecentMerged,
            kReviewsFragment,
            status_fragment());
    }
    return std::format(
        "query($owner: String!, $name: String!, $number: Int!, $cursor: String) {{ "
        "repository(owner: "
        "$owner, name: $name) {{ pullRequest(number: $number) {{ ...pr }} {} }} }}{}{}",
        kRecentMerged,
        kReviewsFragment,
        status_fragment());
}

asio::awaitable<std::expected<Status, std::string>>
fetch_status(GhRunner& gh, std::optional<std::int64_t> pr, const std::filesystem::path& cwd) {
    std::vector<std::string> args{"api", "graphql", "-F", "owner={owner}", "-F", "name={repo}"};
    if (pr) {
        args.insert(args.end(), {"-F", std::format("number={}", *pr)});
    } else {
        args.insert(args.end(), {"-F", "branch={branch}"});
    }
    args.insert(args.end(), {"-f", "query=" + status_query(!pr)});
    auto v = co_await run_json(gh, std::move(args), cwd);
    if (!v) {
        co_return std::unexpected(v.error());
    }
    const json::value* node = pr ? at(*v, {"data", "repository", "pullRequest"})
                                 : at(*v, {"data", "repository", "pullRequests", "nodes"});
    if (!pr && node != nullptr) {
        node = node->is_array() && !node->as_array().empty() ? &node->as_array().front() : nullptr;
    }
    if (node == nullptr || node->is_null()) {
        co_return std::unexpected(
            pr ? std::format("PR #{} not found", *pr)
               : std::string("no PR for the current branch; open one with pr_create"));
    }
    // A partial answer (GraphQL errors beside data, or a list GitHub nulled) never becomes a
    // verdict: a missing thread list would read as "no open threads".
    if (const auto* errors = at(*v, {"errors"});
        errors != nullptr && errors->is_array() && !errors->as_array().empty()) {
        co_return std::unexpected(
            std::format("GitHub returned partial data ({}); no verdict from it, try again",
                        str_at(errors->as_array().front(), {"message"})));
    }
    if (const auto* nodes = at(*node, {"reviewThreads", "nodes"});
        nodes == nullptr || !nodes->is_array()) {
        co_return std::unexpected(
            std::string("the response has no review thread list; no verdict without it"));
    }
    auto facts = facts_from_json(*node);
    if (!facts) {
        co_return std::unexpected(facts.error());
    }
    facts->head_seen = gh.state().first_seen(facts->number, facts->head_sha);
    if (const auto* first = at(*v, {"data", "repository", "recent"}); first != nullptr) {
        const auto merged = co_await recent_merged(gh, *first, cwd);
        if (!merged) {
            co_return std::unexpected(merged.error());
        }
        expect_usual_reviewers(*facts, *merged);
    }
    // Over 100 checks: page the rest, so a long check list can still be judged green.
    if (auto paged = co_await page_contexts(gh, *facts, cwd); !paged) {
        co_return std::unexpected(paged.error());
    }
    // Over 100 threads: the first page alone would undercount and could read as merge-ready.
    if (const auto* more = at(*node, {"reviewThreads", "pageInfo", "hasNextPage"});
        more != nullptr && more->is_bool() && more->as_bool()) {
        auto threads = co_await fetch_threads(gh, facts->number, cwd);
        if (!threads) {
            co_return std::unexpected(threads.error());
        }
        facts->unresolved_threads = unresolved_count(*threads);
    }
    Status s{.facts = std::move(*facts), .decision = {}};
    s.decision = decide(s.facts, gh.state().now());
    co_return s;
}

asio::awaitable<std::string>
rerun_infra_once(GhRunner& gh, const Status& s, const std::filesystem::path& cwd) {
    std::set<std::int64_t> runs;
    bool any = false;
    for (const auto& c : s.facts.checks) {
        if (c.state == CheckState::failure && c.run_id != 0) {
            any = true;
            runs.insert(c.run_id);
        }
    }
    if (!any) {
        co_return "infra: no workflow run to re-run (failed checks are external statuses)";
    }
    // Claimed before any request, so a pr_wait and a pr_status that both see the failure never
    // both restart it.
    std::erase_if(runs, [&gh](std::int64_t run) { return !gh.state().claim_rerun(run); });
    if (runs.empty()) {
        co_return "infra: failed jobs were already re-run once; not a code problem — report it "
                  "(runner, quota or outage)";
    }
    std::string note = "infra: re-ran the failed jobs once (no fix attempted):";
    for (const auto run : runs) {
        // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
        std::vector<std::string> argv{"run", "rerun", std::to_string(run), "--failed"};
        auto r = co_await run_text(gh, std::move(argv), cwd);
        if (r) {
            note += std::format(" run {} restarted;", run);
        } else {
            gh.state().release_rerun(run); // only an accepted restart uses up the one re-run
            note += std::format(
                " run {}: {} (not counted; the next pr_status retries);", run, r.error());
        }
    }
    note += " wait with pr_wait";
    co_return note;
}

asio::awaitable<std::string>
settle_status(GhRunner& gh, const Status& s, const std::filesystem::path& cwd) {
    auto text = render_status(s.facts, s.decision);
    if (s.decision.verdict == Verdict::infra) {
        text += "\n" + co_await rerun_infra_once(gh, s, cwd);
    }
    co_return text;
}

std::optional<std::int64_t> opt_int(const Args& args, std::string_view key) {
    if (const auto* v = args.if_contains(key); v != nullptr && v->is_int64()) {
        return v->as_int64();
    }
    return std::nullopt;
}

bool opt_bool(const Args& args, std::string_view key, bool fallback) {
    if (const auto* v = args.if_contains(key); v != nullptr && v->is_bool()) {
        return v->as_bool();
    }
    return fallback;
}

std::string opt_str(const Args& args, std::string_view key) {
    if (const auto* v = args.if_contains(key); v != nullptr && v->is_string()) {
        return std::string(v->as_string());
    }
    return {};
}

ToolResult no_gh() {
    return fail("gh is not available here (not installed, or `gh auth status` failed); run "
                "`gh auth login`, or use bash with git");
}

namespace {

asio::awaitable<ToolResult> run_pr_status(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    if (gh == nullptr) {
        co_return no_gh();
    }
    auto s = co_await fetch_status(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!s) {
        co_return fail(s.error());
    }
    co_return ok(co_await settle_status(*gh, *s, ctx.cwd));
}

} // namespace

constexpr std::string_view kSchema = R"json({
    "type": "object",
    "properties": {
        "pr": {
            "type": "integer",
            "description": "PR number (default: the current branch's PR)"
        }
    }
})json";

Tool pr_status_tool() {
    return Tool{
        .name = "pr_status",
        .description =
            "One block for a PR (default: the current branch's): verdict (green · pending · "
            "failing · infra · threads · unmergeable · stalled · blocked: billing), head sha, "
            "checks with durations, failed job names, mergeability, review decision, unresolved "
            "thread count, url. infra = jobs that never ran: lol re-runs them once itself. To wait "
            "for pending checks use pr_wait, never a sleep loop.",
        .schema = schema(kSchema),
        .run = run_pr_status,
    };
}

} // namespace lol::tools::forge
