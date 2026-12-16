// pr status (contracts § 3b): the PR in one block, from one GraphQL call (more calls only past 100
// review threads).

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/ci_logs.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/review_text.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <format>
#include <functional>
#include <map>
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
        title checkSuite { app { slug } workflowRun { databaseId } }
        steps(first: 1) { totalCount }
        annotations(first: 5) { nodes { message } }
      }
      ... on StatusContext { context state createdAt description creator { __typename login } })";

// The latest review of each reviewer, with the apps that ran checks on the commit it reviewed
// (every workflow run is a suite of its own, so a commit easily has dozens).
constexpr std::string_view kReviewsFragment = R"(
fragment reviews on PullRequest {
  latestReviews(first: 50) { pageInfo { hasNextPage } nodes { ...reviewed } }
}
fragment reviewed on PullRequestReview {
  author { __typename login }
  comments(first: 1) { nodes { replyTo { id } } }
  commit { oid status { contexts { creator { __typename login } } } checkSuites(first: 100) {
    pageInfo { hasNextPage } nodes { app { slug } status conclusion }
  } }
})";

// The repo's recent merged PRs: which review bot usually takes part (verdict.hpp, Reviewer).
// GitHub cannot order by merge time, but a merge is an update, so the pages go by last update until
// no unseen PR can have merged later (recent_merged).
constexpr std::string_view kRecentMerged =
    "recent: pullRequests(states: MERGED, first: 10, after: $cursor, orderBy: {field: UPDATED_AT, "
    "direction: DESC}) { pageInfo { hasNextPage endCursor } nodes { number mergedAt updatedAt "
    "headRefOid comments(first: 30) { nodes { author { __typename login } } } ...reviews } }";

// Past this many pages (a bulk edit touched every old PR) the history counts as incomplete.
constexpr int kMaxRecentPages = 5;

constexpr int kMaxContextPages = 20; // 2000 checks: past this a server is minting cursors forever

std::string status_fragment() {
    return std::format(R"(
fragment pr on PullRequest {{
  number url state createdAt headRefOid mergeable mergeStateStatus reviewDecision isDraft ...reviews
  reviews(last: 50) {{ nodes {{ ...reviewed }} }}
  files(first: 100) {{ pageInfo {{ hasNextPage }} nodes {{ path }} }}
  said: reviews(last: 50) {{ nodes {{
    author {{ __typename login }} viewerDidAuthor body commit {{ oid }}
    comments(first: 1) {{ nodes {{ replyTo {{ id }} }} }}
  }} }}
  comments(last: 30) {{ nodes {{ author {{ __typename login }} viewerDidAuthor updatedAt body }} }}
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

// A partial answer (GraphQL errors beside data, or a list GitHub nulled) never becomes a verdict: a
// missing thread list would read as "no open threads".
std::expected<void, std::string> refuse_partial(const json::value& response) {
    if (const auto* errors = at(response, {"errors"});
        errors != nullptr && errors->is_array() && !errors->as_array().empty()) {
        return std::unexpected(
            std::format("GitHub returned partial data ({}); no verdict from it, try again",
                        str_at(errors->as_array().front(), {"message"})));
    }
    return {};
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

// The merged PRs to judge the repo's review habits by.
struct History {
    json::value prs;
    bool complete = false; // the kHistory PRs merged last are surely among them
};

// `first` is the page the status query read.
asio::awaitable<std::expected<History, std::string>>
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
        const bool complete =
            more == nullptr || !more->is_bool() || !more->as_bool() || holds_last_merged(prs);
        if (complete || page == kMaxRecentPages) {
            co_return History{.prs = std::move(prs), .complete = complete};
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
        if (auto whole = refuse_partial(*v); !whole) {
            co_return std::unexpected(whole.error());
        }
        const auto* next = at(*v, {"data", "repository", "recent"});
        recent = next != nullptr ? *next : json::value();
    }
}

constexpr std::string_view kWordsQuery =
    "query($owner: String!, $name: String!, $number: Int!) { repository(owner: $owner, name: "
    "$name) { pullRequest(number: $number) { comments(first: 30) { nodes { author { __typename "
    "login } body } } reviews(last: 30) { nodes { author { __typename login } body comments(first: "
    "1) { nodes { replyTo { id } } } } } } } }";

// Did `bot` review this PR? In a comment it must say so. A review has findings on lines, or more to
// say than the line or nothing of a bot that only approves.
bool did_review(const json::value& pr, std::string_view bot) {
    constexpr std::size_t kMoreThanALine = 200;
    const auto by_bot = [&](std::string_view list, auto&& counts) {
        const auto* nodes = at(pr, {list, "nodes"});
        return nodes != nullptr && nodes->is_array() &&
               std::ranges::any_of(nodes->as_array(), [&](const auto& n) {
                   return str_at(n, {"author", "login"}).starts_with(bot) &&
                          counts(n, str_at(n, {"body"}));
               });
    };
    return by_bot("comments",
                  [](const auto&, const std::string& body) { return speaks_of_review(body); }) ||
           by_bot("reviews", [](const auto& review, const std::string& body) {
               const auto* on_lines = at(review, {"comments", "nodes"});
               return speaks_of_review(body) || visible_text(body).size() > kMoreThanALine ||
                      (on_lines != nullptr && on_lines->is_array() &&
                       !on_lines->as_array().empty() &&
                       str_at(on_lines->as_array().front(), {"replyTo", "id"}).empty());
           });
}

// Of the bots without a check that usually come and have not yet, the ones that reviewed the last
// PR they were on. One call per such PR, so nearly always none.
asio::awaitable<std::expected<void, std::string>>
expect_commenters(GhRunner& gh,
                  PrFacts& facts,
                  const std::vector<Commenter>& bots,
                  const std::filesystem::path& cwd) {
    std::map<std::int64_t, json::value> merged; // by number
    for (const auto& bot : bots) {
        if (std::ranges::contains(
                facts.refusals, bot.login, &std::pair<std::string, std::string>::first)) {
            expect_commenter(facts, bot); // it spoke of a review here
            continue;
        }
        if (!merged.contains(bot.pr)) {
            std::vector<std::string> argv{"api",
                                          "graphql",
                                          "-F",
                                          "owner={owner}",
                                          "-F",
                                          "name={repo}",
                                          "-F",
                                          std::format("number={}", bot.pr),
                                          "-f",
                                          "query=" + std::string(kWordsQuery)};
            auto v = co_await run_json(gh, std::move(argv), cwd);
            if (!v) {
                co_return std::unexpected(v.error());
            }
            if (auto whole = refuse_partial(*v); !whole) {
                co_return std::unexpected(whole.error());
            }
            const auto* node = at(*v, {"data", "repository", "pullRequest"});
            merged.emplace(bot.pr, node != nullptr ? *node : json::value());
        }
        if (did_review(merged.at(bot.pr), bot.login)) {
            expect_commenter(facts, bot);
        }
    }
    co_return std::expected<void, std::string>{};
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
               : std::string(
                     "no PR for the current branch; open one with pr_write {action: \"create\"}"));
    }
    if (auto whole = refuse_partial(*v); !whole) {
        co_return std::unexpected(whole.error());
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
        const auto history = co_await recent_merged(gh, *first, cwd);
        if (!history) {
            co_return std::unexpected(history.error());
        }
        const auto commenters = expect_usual_reviewers(*facts, history->prs, history->complete);
        if (auto read = co_await expect_commenters(gh, *facts, commenters, cwd); !read) {
            co_return std::unexpected(read.error());
        }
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
    for (auto& r : s.facts.reviewers) {
        r.absent = gh.state().was_absent(s.facts.number, r.login);
    }
    s.decision = decide(s.facts, gh.state().now());
    for (const auto& r : s.facts.reviewers) {
        if (r.reviewed_head) {
            gh.state().note_absent(s.facts.number, r.login, false);
        } else if (s.decision.verdict == Verdict::unreviewed && r.refused.empty() &&
                   std::ranges::contains(s.decision.missing, r.login)) {
            gh.state().note_absent(s.facts.number, r.login, true);
        }
    }
    co_return s;
}

namespace {

constexpr std::size_t kMaxJudged = 5; // more red jobs than this are the change's fault

// Why these failed jobs may be re-run: the words for the status; empty when one of them is the
// change's fault.
asio::awaitable<std::string> excuse(GhRunner& gh,
                                    const Status& s,
                                    const std::vector<const Check*>& failed,
                                    const std::filesystem::path& cwd) {
    if (s.decision.verdict == Verdict::infra) {
        co_return "they never ran";
    }
    if (failed.size() > kMaxJudged) {
        co_return std::string();
    }
    bool outage = true;
    for (const auto* c : failed) {
        if (c->steps == 0) {
            continue;
        }
        auto why = gh.state().judged(c->job_id);
        if (!why) {
            std::vector<std::string> argv{
                "api", std::format("repos/{{owner}}/{{repo}}/actions/jobs/{}/logs", c->job_id)};
            const auto log = co_await run_text(gh, std::move(argv), cwd);
            if (!log) {
                co_return std::string(); // nothing is known, so nothing is excused
            }
            why = blame(*log, s.facts.changed);
            gh.state().note_judged(c->job_id, *why);
        }
        if (why == Blame::change) {
            co_return std::string();
        }
        outage = outage && why == Blame::infrastructure;
    }
    co_return outage ? "they ended on an outage, not on the code"
                     : "no error line names a file this PR changes, so it may be a flaky test. "
                       "When your change can be the cause all the same, fix it now";
}

} // namespace

asio::awaitable<Settled>
settle_status(GhRunner& gh, const Status& s, const std::filesystem::path& cwd) {
    Settled out{.text = render_status(s.facts, s.decision)};
    std::vector<const Check*> fresh;
    std::set<std::int64_t> runs;
    std::set<std::string> flaky;
    bool external = false;
    bool waiting = false;
    bool again = false;
    for (const auto& c : s.facts.checks) {
        const auto rerun = c.run_id != 0 ? gh.state().rerun_of(c.run_id) : std::nullopt;
        if (c.state == CheckState::failure) {
            if (c.run_id == 0) {
                external = true;
            } else if (!rerun) {
                fresh.push_back(&c);
                runs.insert(c.run_id);
            } else {
                // GitHub may still show the result from before the re-run; but one that never
                // starts is not waited for for ever.
                const bool before = rerun->ids.contains(c.job_id);
                const bool soon = gh.state().now() - rerun->at < kNoChecksStall;
                (before && soon ? waiting : again) = true;
            }
        } else if (c.state == CheckState::success && rerun) {
            flaky.insert(rerun->jobs);
        }
    }
    const auto verdict = s.decision.verdict;
    if (verdict == Verdict::green || verdict == Verdict::unreviewed) {
        for (const auto& jobs : flaky) {
            out.text += std::format("\nred first, then green on the same commit: {}. Say so in the "
                                    "report (flaky, or an outage)",
                                    jobs);
        }
        co_return out;
    }
    if (verdict != Verdict::infra && verdict != Verdict::failing) {
        co_return out;
    }
    if (again || external || fresh.empty()) {
        out.rerunning = waiting && !again && !external;
        if (out.rerunning) {
            out.text +=
                "\nthe failed jobs were already re-run once; their result is still to come: "
                "pr {action: \"wait\"}";
        } else if (again) {
            out.text +=
                "\nthe failed jobs were already re-run once and are red again: real, or the "
                "outage lasts. pr {action: \"logs\"}";
        } else if (verdict == Verdict::infra) {
            out.text += "\nno workflow run to re-run (failed checks are external statuses)";
        }
        co_return out;
    }
    const auto why = co_await excuse(gh, s, fresh, cwd);
    if (why.empty()) {
        co_return out;
    }
    // GitHub refuses to re-run jobs of a workflow run that is not over, and one that waits for an
    // approval or a runner may never be.
    const auto unfinished = std::ranges::find_if(s.facts.checks, [&runs](const Check& c) {
        return c.state == CheckState::pending && runs.contains(c.run_id);
    });
    if (unfinished != s.facts.checks.end()) {
        std::optional<TimePoint> red_since;
        for (const auto* c : fresh) {
            red_since = std::max(red_since, c->completed);
        }
        out.rerunning = unfinished->conclusion != "WAITING" && red_since &&
                        gh.state().now() - *red_since < kPendingStall;
        out.text +=
            out.rerunning
                ? std::format("\nthe failed jobs will be re-run once when the rest of their "
                              "run is over ({}): pr {{action: \"wait\"}}",
                              why)
                : std::format("\nnot re-run ({}): GitHub re-runs nothing while {} of the "
                              "same run is {}. pr {{action: \"logs\"}}; cancel the run if "
                              "nobody will finish it, and the next status re-runs it",
                              why,
                              unfinished->name,
                              unfinished->conclusion);
        co_return out;
    }
    std::string note;
    for (const auto run : runs) {
        std::string jobs;
        std::set<std::int64_t> ids;
        for (const auto* c : fresh) {
            if (c->run_id == run) {
                jobs += (jobs.empty() ? "" : ", ") + c->name;
                ids.insert(c->job_id);
            }
        }
        // Claimed before the request, so a wait and a status that both see the failure never both
        // restart it.
        if (!gh.state().claim_rerun(run, std::move(jobs), std::move(ids))) {
            note += std::format(" run {} was already re-run once;", run);
            out.rerunning = true;
            continue;
        }
        // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
        std::vector<std::string> argv{"run", "rerun", std::to_string(run), "--failed"};
        if (auto r = co_await run_text(gh, std::move(argv), cwd)) {
            note += std::format(" run {} restarted;", run);
            out.rerunning = true;
        } else {
            gh.state().release_rerun(run); // only an accepted restart uses up the one re-run
            note += std::format(
                " run {}: {} (not counted; the next status check retries);", run, r.error());
        }
    }
    out.text += std::format("\nre-ran the failed jobs once ({}):{} wait with pr {{action: "
                            "\"wait\"}}",
                            why,
                            note);
    co_return out;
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
    return fail("gh is not available here (not installed, or not logged in); run "
                "`gh auth login`, or use bash with git");
}

asio::awaitable<ToolResult> pr_status_action(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    auto s = co_await fetch_status(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!s) {
        co_return fail(s.error());
    }
    co_return ok((co_await settle_status(*gh, *s, ctx.cwd)).text);
}

} // namespace lol::tools::forge
