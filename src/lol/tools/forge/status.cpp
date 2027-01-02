// pr status (contracts § 3b): the PR in one block, from one GraphQL call (more calls only past 100
// review threads).

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/ci_logs.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/review_text.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <functional>
#include <map>
#include <optional>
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
        title detailsUrl checkSuite { app { slug }
          workflowRun { databaseId event workflow { name databaseId } } }
        steps(first: 1) { totalCount }
        annotations(first: 5) { nodes { message } }
      }
      ... on StatusContext { context state createdAt description targetUrl creator { __typename login } })";

// The workflow runs of a commit, as read_commit() reads them.
constexpr std::string_view kSuiteFields =
    "checkSuites(first: 100) { nodes { status conclusion updatedAt workflowRun { databaseId "
    "workflow { name databaseId } } } }";

// The latest review of each reviewer: which bots took part, and how many heads they reviewed.
constexpr std::string_view kReviewsFragment = R"(
fragment reviews on PullRequest {
  latestReviews(first: 50) { nodes {
    state author { __typename login } comments(first: 1) { nodes { replyTo { id } } } commit { oid }
  } }
})";

constexpr int kMaxContextPages = 20; // 2000 checks: past this a server is minting cursors forever
constexpr int kBranchCandidates = 5; // PRs of one branch name: ours, and forks' of the same name

std::string status_fragment() {
    return std::format(R"(
fragment pr on PullRequest {{
  number url state createdAt mergedAt mergeCommit {{ oid }} headRefOid headRefName baseRefName isCrossRepository headRepositoryOwner {{ login }} isMergeQueueEnabled
  isInMergeQueue mergeQueueEntry {{ position state enqueuedAt }} author {{ login }}
  queueDrops: timelineItems(last: 1, itemTypes: [REMOVED_FROM_MERGE_QUEUE_EVENT]) {{ nodes {{
    ... on RemovedFromMergeQueueEvent {{ reason createdAt beforeCommit {{
      parents(first: 3) {{ nodes {{ oid }} }}
      statusCheckRollup {{ contexts(first: 50) {{ nodes {{
        ... on CheckRun {{ name conclusion checkSuite {{ workflowRun {{ databaseId }} }} }}
      }} }} }}
    }} }}
  }} }}
  mergeable mergeStateStatus reviewDecision isDraft ...reviews
  baseRef {{ target {{ ... on Commit {{ statusCheckRollup {{ state }} }} }} }}
  repository {{ workflows: object(expression: "HEAD:.github/workflows") {{ __typename }} }}
  files(first: 100) {{ pageInfo {{ hasNextPage endCursor }} nodes {{ path }} }}
  said: reviews(last: 100) {{ pageInfo {{ hasPreviousPage startCursor }} nodes {{ {} }} }}
  comments(last: 30) {{ pageInfo {{ hasPreviousPage }} nodes {{
    id url isMinimized authorAssociation author {{ __typename login }} viewerDidAuthor createdAt updatedAt body
  }} }}
  reviewThreads(first: 100) {{ pageInfo {{ hasNextPage }} nodes {{ isResolved }} }}
  commits(last: 1) {{ nodes {{ commit {{
    committedDate
    {}
    statusCheckRollup {{ contexts(first: 100) {{ pageInfo {{ hasNextPage endCursor }} nodes {{{}
    }} }} }}
  }} }} }}
}})",
                       kReviewFields,
                       kSuiteFields,
                       kContextFields);
}

std::string landed_query() {
    return std::format(
        "query($owner: String!, $name: String!, $sha: GitObjectID!, $base: String!, $cursor: "
        "String) {{ repository(owner: $owner, name: $name) {{ ref(qualifiedName: $base) {{ target "
        "{{ oid }} }} object(oid: $sha) {{ ... on Commit {{ committedDate {} statusCheckRollup {{ "
        "contexts(first: 100, after: $cursor) {{ pageInfo {{ hasNextPage endCursor }} nodes {{{} "
        "}} }} }} }} }} }} }}",
        kSuiteFields,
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
        auto argv = pr_query(contexts_query(), facts.number);
        argv.insert(argv.end(), {"-f", "cursor=" + facts.checks_cursor});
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

// GitHub lists at most 3000 files of a PR: 30 pages.
constexpr int kMaxFilePages = 30;

constexpr std::string_view kFilesQuery =
    "query($owner: String!, $name: String!, $number: Int!, $cursor: String) { repository(owner: "
    "$owner, name: $name) { pullRequest(number: $number) { files(first: 100, after: $cursor) { "
    "pageInfo { hasNextPage endCursor } nodes { path } } } } }";

// The changed files past the first 100, so a big PR's failures can still be told apart from the
// change. A list that does not page to its end is left empty (not known whole): nothing is
// excused then, and the status still has its verdict.
asio::awaitable<void> page_files(GhRunner& gh, PrFacts& facts, const std::filesystem::path& cwd) {
    std::set<std::string> cursors;
    bool whole = false;
    for (int page = 0; page < kMaxFilePages && cursors.insert(facts.files_cursor).second; ++page) {
        auto argv = pr_query(kFilesQuery, facts.number);
        argv.insert(argv.end(), {"-f", "cursor=" + facts.files_cursor});
        auto v = co_await run_json(gh, std::move(argv), cwd);
        const auto* files = v ? at(*v, {"data", "repository", "pullRequest", "files"}) : nullptr;
        const auto* nodes = files != nullptr ? at(*files, {"nodes"}) : nullptr;
        const auto* more = files != nullptr ? at(*files, {"pageInfo", "hasNextPage"}) : nullptr;
        if (nodes == nullptr || !nodes->is_array() || more == nullptr || !more->is_bool()) {
            break;
        }
        for (const auto& n : nodes->as_array()) {
            facts.changed.push_back(str_at(n, {"path"}));
        }
        if (!more->as_bool()) {
            whole = true;
            break;
        }
        facts.files_cursor = str_at(*files, {"pageInfo", "endCursor"});
    }
    if (!whole) {
        facts.changed.clear();
    }
    facts.files_cursor.clear();
}

// Every check name `base` requires: its rulesets' required status checks and its classic branch
// protection's. Read before a blocked green head is called green: a required check that never
// registered is in neither the rollup nor GitHub's mergeability words.
asio::awaitable<std::expected<std::vector<std::string>, std::string>>
required_checks(GhRunner& gh, const std::string& base, const std::filesystem::path& cwd) {
    std::vector<std::string> names;
    std::vector<std::string> rules_args{
        "api",
        std::format("repos/{{owner}}/{{repo}}/rules/branches/{}?per_page=100", url_segment(base))};
    auto rules = co_await run_json(gh, std::move(rules_args), cwd);
    if (!rules) {
        co_return std::unexpected(std::format("rules of {}: {}", base, rules.error()));
    }
    if (rules->is_array()) {
        for (const auto& rule : rules->as_array()) {
            const auto* list = at(rule, {"parameters", "required_status_checks"});
            if (str_at(rule, {"type"}) != "required_status_checks" || list == nullptr ||
                !list->is_array()) {
                continue;
            }
            for (const auto& check : list->as_array()) {
                if (auto name = str_at(check, {"context"}); !name.empty()) {
                    names.push_back(std::move(name));
                }
            }
        }
    }
    std::vector<std::string> branch_args{
        "api", std::format("repos/{{owner}}/{{repo}}/branches/{}", url_segment(base))};
    auto branch = co_await run_json(gh, std::move(branch_args), cwd);
    if (!branch) {
        co_return std::unexpected(std::format("protection of {}: {}", base, branch.error()));
    }
    if (const auto* contexts = at(*branch, {"protection", "required_status_checks", "contexts"});
        contexts != nullptr && contexts->is_array()) {
        for (const auto& c : contexts->as_array()) {
            if (c.is_string() && !c.as_string().empty()) {
                names.emplace_back(c.as_string().data(), c.as_string().size());
            }
        }
    }
    std::ranges::sort(names);
    const auto dup = std::ranges::unique(names);
    names.erase(dup.begin(), dup.end());
    co_return names;
}

// The PR of the current branch among the newest few with that branch name: one whose head is
// in this repository or the viewer's own fork (another fork can use the same name), an open one
// before a closed one, then the newest. nullptr when none is: never a stranger's verdict.
const json::value* branch_pr(const json::value& response) {
    const auto* nodes = at(response, {"data", "repository", "pullRequests", "nodes"});
    if (nodes == nullptr || !nodes->is_array() || nodes->as_array().empty()) {
        return nullptr;
    }
    const auto viewer = str_at(response, {"data", "viewer", "login"});
    const auto rank = [&viewer](const json::value& n) {
        const auto* cross = at(n, {"isCrossRepository"});
        const bool ours =
            cross == nullptr || !cross->is_bool() || !cross->as_bool() ||
            (!viewer.empty() && str_at(n, {"headRepositoryOwner", "login"}) == viewer);
        return (ours ? 2 : 0) + (str_at(n, {"state"}) == "OPEN" ? 1 : 0);
    };
    const json::value* best = nullptr;
    int best_rank = 1;                        // a fork's of the same name is never this checkout's
    for (const auto& n : nodes->as_array()) { // newest first: a tie keeps the newer
        if (const auto r = rank(n); r > best_rank) {
            best = &n;
            best_rank = r;
        }
    }
    return best;
}

// Why an answer holds no PR, when that is not "there is none": GitHub could not finish it, or the
// login sees no such repository.
std::string why_missing(const json::value& response) {
    const auto* errors = at(response, {"errors"});
    if (errors == nullptr || !errors->is_array() || errors->as_array().empty()) {
        return {};
    }
    const auto& first = errors->as_array().front();
    if (str_at(first, {"type"}) != "NOT_FOUND") {
        return refuse_partial(response).error();
    }
    const auto* path = at(first, {"path"});
    return path != nullptr && path->is_array() &&
                   std::ranges::contains(path->as_array(), json::value("pullRequest"))
               ? std::string()
               : str_at(first, {"message"});
}

// A count GitHub printed through --jq; nullopt when it is not one.
std::optional<long long> count_of(const std::expected<std::string, Failed>& out) {
    if (!out) {
        return std::nullopt;
    }
    std::string_view text = *out;
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    long long n = -1;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (ec != std::errc{} || end != text.data() + text.size() || n < 0) {
        return std::nullopt;
    }
    return n;
}

// A head with no check at all: is there CI to give one? True only when GitHub says, now, that
// nothing will: no check app reported a suite with runs on this head, the default branch has no
// workflow, the PR adds none, and the base requires no check. Anything unread is no proof: false.
asio::awaitable<bool>
no_ci_at_all(GhRunner& gh, const PrFacts& f, const std::filesystem::path& cwd) {
    if (f.changed.empty() || std::ranges::any_of(f.changed, [](const std::string& p) {
            return p.starts_with(".github/workflows/");
        })) {
        co_return false; // the PR brings its own workflow, or its files are not known
    }
    // An Actions suite with no run is what every push leaves; another app's suite is CI to come.
    std::vector<std::string> suites_args{
        "api",
        std::format("repos/{{owner}}/{{repo}}/commits/{}/check-suites", f.head_sha),
        "--jq",
        "[.check_suites[] | select(.latest_check_runs_count > 0 or .app.slug != "
        "\"github-actions\")] | length"};
    if (count_of(co_await run_text(gh, std::move(suites_args), cwd)) != 0) {
        co_return false;
    }
    std::vector<std::string> workflows_args{
        "api", "repos/{owner}/{repo}/actions/workflows", "--jq", ".total_count"};
    if (count_of(co_await run_text(gh, std::move(workflows_args), cwd)) != 0) {
        co_return false;
    }
    auto required = co_await required_checks(gh, f.base_ref, cwd);
    co_return required && required->empty();
}

} // namespace

std::string status_query(bool by_branch) {
    if (by_branch) {
        return std::format(
            "query($owner: String!, $name: String!, $branch: String!) {{ viewer {{ login }} "
            "repository(owner: $owner, "
            "name: $name) {{ pullRequests(headRefName: $branch, first: {}, orderBy: {{field: "
            "CREATED_AT, direction: DESC}}) {{ nodes {{ ...pr }} }} }} }}{}{}",
            kBranchCandidates,
            kReviewsFragment,
            status_fragment());
    }
    return std::format("query($owner: String!, $name: String!, $number: Int!) {{ "
                       "repository(owner: "
                       "$owner, name: $name) {{ pullRequest(number: $number) {{ ...pr }} }} }}{}{}",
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
    const json::value* node = pr ? at(*v, {"data", "repository", "pullRequest"}) : branch_pr(*v);
    if (node == nullptr || node->is_null()) {
        if (auto why = why_missing(*v); !why.empty()) {
            co_return std::unexpected(std::move(why));
        }
        co_return std::unexpected(
            pr ? std::format("PR #{} not found", *pr)
               : std::format("no PR of this repository or your fork for the current branch "
                             "among the newest {} of that name; open one with pr_write {{action: "
                             "\"create\"}}, or name it: pr {{pr: <number>}}",
                             kBranchCandidates));
    }
    if (auto whole = refuse_partial(*v); !whole) {
        co_return std::unexpected(whole.error());
    }
    if (const auto* nodes = at(*node, {"reviewThreads", "nodes"});
        nodes == nullptr || !nodes->is_array()) {
        co_return std::unexpected(
            std::string("the response has no review thread list; no verdict without it"));
    }
    auto facts = facts_from_json(*node, gh.known());
    if (!facts) {
        co_return std::unexpected(facts.error());
    }
    facts->head_seen = gh.state().first_seen(facts->number, facts->head_sha);
    facts->unknown_since =
        gh.state().unknown_since(facts->number,
                                 facts->head_sha,
                                 facts->mergeable == "UNKNOWN" || facts->merge_state == "UNKNOWN");
    // Over 100 checks: page the rest, so a long check list can still be judged green.
    if (auto paged = co_await page_contexts(gh, *facts, cwd); !paged) {
        co_return std::unexpected(paged.error());
    }
    drop_superseded(facts->checks);
    set_refused_apart(*facts);
    if (!facts->files_cursor.empty()) {
        co_await page_files(gh, *facts, cwd);
    }
    if (facts->checks.empty() && facts->state == "OPEN") {
        facts->no_ci = co_await no_ci_at_all(gh, *facts, cwd);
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
    // Over 30 comments: a request further up has no answer all the same, and one read before can
    // have been edited.
    if (const auto* more = at(*node, {"comments", "pageInfo", "hasPreviousPage"});
        facts->state == "OPEN" && more != nullptr && more->is_bool() && more->as_bool()) {
        const auto whole = co_await fetch_conversation(gh, facts->number, facts->url, cwd);
        if (!whole) {
            co_return std::unexpected(whole.error());
        }
        facts->unanswered = unanswered_of(*whole, str_at(*node, {"author", "login"}), gh.known());
    }
    Status s{.facts = std::move(*facts), .decision = {}};
    s.decision = decide(s.facts, gh.state().now());
    // The reviews before the newest 100, once there is something to tell: who said what outside the
    // threads, and in which round this is.
    if (const auto* more = at(*node, {"said", "pageInfo", "hasPreviousPage"});
        s.decision.verdict != Verdict::pending && s.facts.state == "OPEN" && more != nullptr &&
        more->is_bool() && more->as_bool()) {
        const auto* newest = at(*node, {"said"});
        auto reviews = co_await all_reviews(gh, s.facts.number, newest, cwd);
        if (!reviews) {
            co_return std::unexpected(reviews.error());
        }
        auto all = *node;
        all.as_object()["said"] = json::object{{"nodes", std::move(*reviews)}};
        if (auto told = facts_from_json(all, gh.known())) {
            s.facts.outside = std::move(told->outside);
            s.facts.review_rounds = told->review_rounds;
            s.decision = decide(s.facts, gh.state().now());
        }
    }
    if (s.decision.verdict == Verdict::green && !s.decision.rule.empty()) {
        // Green, yet GitHub blocks it: a required check that never registered must not be the
        // rule an admin merge goes past. Unreadable requirements give no verdict.
        auto required = co_await required_checks(gh, s.facts.base_ref, cwd);
        if (!required) {
            co_return std::unexpected(std::format(
                "GitHub holds {} against a green head, and the required checks could not be "
                "read ({}): no verdict without them",
                s.decision.rule,
                required.error()));
        }
        s.facts.required_checks = std::move(*required);
        s.decision = decide(s.facts, gh.state().now());
    }
    co_return s;
}

asio::awaitable<std::expected<Landed, std::string>>
fetch_landed(GhRunner& gh, const Repo& repo, const std::string& sha, const std::string& base) {
    Landed out;
    auto& f = out.facts;
    f.known = gh.known();
    f.state = "OPEN";
    f.mergeable = "MERGEABLE";
    f.head_sha = sha;
    std::set<std::string> cursors;
    for (;;) {
        std::vector<std::string> argv{"api",
                                      "graphql",
                                      "--hostname",
                                      repo.host,
                                      "-f",
                                      "owner=" + repo.owner,
                                      "-f",
                                      "name=" + repo.name,
                                      "-f",
                                      "sha=" + sha,
                                      "-f",
                                      "base=refs/heads/" + base,
                                      "-f",
                                      "query=" + landed_query()};
        if (!f.checks_cursor.empty()) {
            argv.insert(argv.end(), {"-f", "cursor=" + f.checks_cursor});
        }
        // Nothing here needs a checkout, and the one that merged may be a worktree that is gone.
        const auto v = co_await run_json(gh, std::move(argv), "/");
        if (!v) {
            co_return std::unexpected(v.error());
        }
        if (auto whole = refuse_partial(*v); !whole) {
            co_return std::unexpected(whole.error());
        }
        const auto* commit = at(*v, {"data", "repository", "object"});
        if (commit == nullptr || !commit->is_object()) {
            co_return std::unexpected(std::format("GitHub shows no commit {}", sha));
        }
        f.open_runs.clear(); // every page has them all
        read_commit(*commit, f);
        out.tip = str_at(*v, {"data", "repository", "ref", "target", "oid"});
        if (!f.checks_incomplete) {
            break;
        }
        if (f.checks_cursor.empty() || !cursors.insert(f.checks_cursor).second ||
            cursors.size() == kMaxContextPages) {
            co_return std::unexpected(
                std::format("the check list of {} did not page to its end", sha));
        }
    }
    drop_superseded(f.checks);
    set_refused_apart(f);
    co_return out;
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
            auto path = std::format("repos/{{owner}}/{{repo}}/actions/jobs/{}/logs", c->job_id);
            const auto log = co_await run_raw(gh, std::move(path), cwd);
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

// CI is over and passed on this head, whatever else is in the way of a merge. A workflow's own
// word: what other apps post is there before any workflow is.
bool ci_passed(const Status& s) {
    const auto any = [&s](CheckState state) {
        return std::ranges::contains(s.facts.checks, state, &Check::state);
    };
    return s.decision.verdict == Verdict::green ||
           (!any(CheckState::failure) && !any(CheckState::pending) && s.facts.open_runs.empty() &&
            std::ranges::any_of(s.facts.checks, [](const Check& c) {
                return c.run_id != 0 && c.state == CheckState::success;
            }));
}

// Red, fix, red: each push is a wait of its own, and nothing else in a run counts them.
std::string guesses(GhRunner& gh, const Status& s) {
    constexpr std::size_t kInARow = 3;
    if (s.decision.verdict != Verdict::failing) {
        return {};
    }
    const auto red = gh.state().note_red(s.facts.url, s.facts.head_sha);
    return red < kInARow
               ? std::string()
               : std::format("\n{} heads of this PR failed in a row: stop pushing guesses. "
                             "Reproduce the failure here first and see it pass here; if you have, "
                             "give it to the strongest model: task {{model: \"strong\"}}",
                             red);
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
    if (ci_passed(s)) {
        gh.state().note_passed(s.facts.url);
    }
    const auto verdict = s.decision.verdict;
    if (verdict == Verdict::green) {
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
        }
        if (again || external) {
            out.text += guesses(gh, s);
        }
        co_return out;
    }
    const auto why = co_await excuse(gh, s, fresh, cwd);
    if (why.empty()) {
        out.text += guesses(gh, s);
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
                              "same run is {}. Read pr {{action: \"logs\"}}; if nothing there "
                              "is for you to fix, report it",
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
            // Refused for good, not for now: a push is what starts it again.
            const auto& [refusal, said] = r.error();
            const bool may_not =
                !said.contains("rate limit") &&
                (said.contains("HTTP 403") || said.contains("Must have admin rights"));
            note += std::format(" run {}: {} ({});",
                                run,
                                refusal,
                                may_not ? "the gh login may not re-run it: `git commit "
                                          "--allow-empty -m 'ci: run again'` and a push start it "
                                          "again"
                                        : "not counted; the next status check retries");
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
    auto text = (co_await settle_status(*gh, *s, ctx.cwd)).text;
    note_shown(gh->state(), *s);
    // A rule GitHub still holds on a green head: say now whether pr_write merge can pass it (the
    // role is read once per session).
    if (!s->decision.rule.empty()) {
        if (auto repo = co_await repo_info(*gh, ctx.cwd); repo) {
            text += repo->viewer_permission == "ADMIN"
                        ? std::format("\nyou are ADMIN on {}: pr_write {{action: \"merge\"}} "
                                      "merges past {}",
                                      repo->name_with_owner,
                                      s->decision.rule)
                        : std::format("\nyou are {} on {}, not ADMIN: the merge will report "
                                      "blocked: needs admin",
                                      repo->viewer_permission.empty() ? "of unknown role"
                                                                      : repo->viewer_permission,
                                      repo->name_with_owner);
        }
    }
    co_return ok(std::move(text));
}

} // namespace lol::tools::forge
