// pr_status (contracts § 3b): the PR in one block, from one GraphQL call (more calls only past 100
// review threads).

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <format>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::string_view kFragment = R"(
fragment pr on PullRequest {
  number url state headRefOid mergeable mergeStateStatus reviewDecision isDraft
  reviewThreads(first: 100) { pageInfo { hasNextPage } nodes { isResolved } }
  commits(last: 1) { nodes { commit {
    committedDate
    statusCheckRollup { contexts(first: 100) { pageInfo { hasNextPage } nodes {
      __typename
      ... on CheckRun {
        name status conclusion startedAt completedAt databaseId
        checkSuite { workflowRun { databaseId } }
        steps(first: 1) { totalCount }
        annotations(first: 5) { nodes { message } }
      }
      ... on StatusContext { context state createdAt }
    } } }
  } } }
})";

} // namespace

std::string status_query(bool by_branch) {
    if (by_branch) {
        return std::format(
            "query($owner: String!, $name: String!, $branch: String!) {{ repository(owner: $owner, "
            "name: $name) {{ pullRequests(headRefName: $branch, first: 1, orderBy: {{field: "
            "CREATED_AT, direction: DESC}}) {{ nodes {{ ...pr }} }} }} }}{}",
            kFragment);
    }
    return std::format("query($owner: String!, $name: String!, $number: Int!) {{ repository(owner: "
                       "$owner, name: $name) {{ pullRequest(number: $number) {{ ...pr }} }} }}{}",
                       kFragment);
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
    facts->head_seen = gh.state().first_seen(facts->head_sha);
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
            if (!gh.state().reran(c.run_id)) {
                runs.insert(c.run_id);
            }
        }
    }
    if (!any) {
        co_return "infra: no workflow run to re-run (failed checks are external statuses)";
    }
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
            gh.state().mark_reran(run); // only an accepted restart uses up the one re-run
            note += std::format(" run {} restarted;", run);
        } else {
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
