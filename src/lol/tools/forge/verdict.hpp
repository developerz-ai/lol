#pragma once

// The PR verdict (contracts § 3b): one word the agent acts on, decided by a pure function over the
// facts one GraphQL call gathered. Table-tested in tests/forge_verdict_test.cpp.

#include "lol/tools/forge/threads.hpp"

#include <boost/json/value.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::forge {

using TimePoint = std::chrono::system_clock::time_point;

enum class Verdict : std::uint8_t {
    green,       // every check passed, mergeable, no open threads
    pending,     // checks still running, in the merge queue, or GitHub computing mergeability
    failing,     // a check failed: fix the code
    infra,       // every failed job recorded zero steps: never ran; re-run once, no fix attempt
    threads,     // unresolved review threads
    unmergeable, // conflicts, behind, blocked by rules, draft
    stalled,     // no checks for 15 min, pending for more than 2 h, or a workflow nobody allowed
    billing,     // a check annotation names a billing/account lock: a money stop
    no_ci,       // no check on the head, and the repository has no CI to give one: never green
};

[[nodiscard]] std::string_view to_string(Verdict v) noexcept;

enum class CheckState : std::uint8_t {
    pending,
    success,
    failure,
    skipped,
    refused, // failed, and says that its own quota is used up: not a word about the change
};

struct Check {
    std::string name;
    CheckState state = CheckState::pending;
    std::string conclusion; // GitHub's word (SUCCESS, FAILURE, TIMED_OUT, …), for display
    std::optional<TimePoint> started;
    std::optional<TimePoint> completed;
    int steps = -1; // recorded steps of a job; -1 = no job (another app's check, a status context)
    std::vector<std::string> annotations;
    std::int64_t run_id = 0;      // workflow run (for `gh run rerun`)
    std::int64_t job_id = 0;      // check run databaseId = Actions job id (for its log)
    std::int64_t workflow_id = 0; // its workflow's databaseId: display names can repeat
    std::string app;              // slug of the GitHub App that posted it, also of a status context
    std::string title;            // its own summary line ("Review rate limited")
    std::string link;             // where its details are, when they are not on GitHub Actions
    std::string workflow;         // the workflow of its run, when Actions ran it
    std::string event;            // what started that run: push, pull_request, …
};

// A check run again (a re-run, the same workflow on a newer push of the same head) replaces the
// earlier one: only the newest per name, workflow, event and app stays. The rollup can hold both.
// Two jobs of one workflow run that share a name both stay: GitHub names no attempt.
void drop_superseded(std::vector<Check>& checks);

struct PrFacts;

// A review app that has no quota left fails its check, and no push mends that: such a check becomes
// `refused`. Never a job of a workflow, nor another app's (a CI service out of credits ran no
// test).
void set_refused_apart(PrFacts& facts);

// A workflow run on the head that is not over.
struct OpenRun {
    std::int64_t id = 0;
    std::string workflow;
    std::int64_t workflow_id = 0;   // Check::workflow_id
    std::optional<TimePoint> since; // when GitHub last updated it
};

// A person of the repository commented on the PR, outside its threads, and nobody answered yet.
struct Unanswered {
    std::string id;      // pr_write reply answers it by this
    std::string updated; // GitHub's updatedAt: an edit is something new to read
    std::string author;
    std::string said; // its first line, cut
};

// Those among `comments` (answers marked: threads.hpp); never the PR author's own.
[[nodiscard]] std::vector<Unanswered> unanswered_of(std::span<const ConversationComment> comments,
                                                    std::string_view opener,
                                                    const config::Scrubber* known = nullptr);

struct PrFacts {
    // Ordered by alignment, the ints and bools last, so the struct carries no padding to speak of.
    std::int64_t number = 0;
    std::string url;
    std::string state; // OPEN, MERGED, CLOSED
    std::string head_sha;
    std::string base_ref;    // the branch it merges into
    std::string head_ref;    // the branch it merges from
    std::string merge_sha;   // the commit it became on its base, once merged
    std::string mergeable;   // MERGEABLE, CONFLICTING, UNKNOWN
    std::string merge_state; // mergeStateStatus: CLEAN, BEHIND, BLOCKED, DIRTY, DRAFT, …
    std::string review_decision;
    std::optional<TimePoint> opened;
    std::optional<TimePoint> merged;
    std::optional<TimePoint> head_committed;
    std::optional<TimePoint>
        head_seen; // when lol first saw this head; the stall clocks run from it
    std::optional<TimePoint> unknown_since; // GitHub has not known mergeability since then
    std::string checks_cursor;              // where the next page of contexts starts
    std::vector<Check> checks;
    std::vector<OpenRun> open_runs; // but none that waits for an approval: its waiting job says so
    std::vector<std::string> bots_here; // every bot that reviewed or commented on the PR
    std::vector<std::pair<std::string, std::string>> refusals; // bot → how it said it will not
    std::set<std::string> outside;                             // who said something outside threads
    std::vector<Unanswered> unanswered;                        // of the whole conversation
    std::vector<std::string> changes_by; // whose latest review requests changes
    std::vector<std::string> unapproved; // workflows that wait for a maintainer to allow them
    std::string dropped; // the merge queue's last drop, in words; empty: none, or an earlier head's
    std::optional<TimePoint> queued_at; // in the merge queue since then
    std::string queue_state;            // its entry there: "position 2, awaiting_checks"
    std::vector<std::string> changed;   // the paths it changes; empty when not all were read
    std::string
        files_cursor; // non-empty: `changed` holds a first page; fetch_status pages the rest
    // The check names the base branch requires (branch protection and rulesets). Read only when
    // the rest is green and GitHub still blocks the merge: a required check that never registered
    // on this head is absent from `checks`, and must not read as passed. nullopt: not read.
    std::optional<std::vector<std::string>> required_checks;
    // Whose keys no cut title or comment goes through (GhRunner::known()).
    const config::Scrubber* known = nullptr;
    int unresolved_threads = 0;
    int review_rounds = 0;    // heads of this PR that bots reviewed
    bool cross_repo = false;  // the head branch lives in another repository (a fork)
    bool merge_queue = false; // the base has a merge queue: it builds on the base's tip itself
    bool queued = false;      // this PR is in it
    bool draft = false;
    // Of an open PR: the base's tip has no check and no status, so a push there starts none.
    bool base_unchecked = false;
    bool has_workflows = false;     // the default branch has one, or the PR adds one
    bool workflow_seen = false;     // the head has a workflow run, over or not
    bool checks_incomplete = false; // more contexts than the first page held (fetch_status pages)
    // Read only for a head with no check at all: the repository has no workflow, no check app
    // reported a suite on the head, the PR adds no workflow and the base requires no check.
    bool no_ci = false;
};

struct Decision {
    Verdict verdict = Verdict::pending;
    std::string reason; // one line: why this verdict
    // Green, but GitHub's branch rules still block the merge for this (a required review nobody
    // can give, "up to date" on a head that is): pr_write merge may merge past it as an admin.
    std::string rule{};
};

inline constexpr auto kNoChecksStall = std::chrono::minutes(15);
inline constexpr auto kPendingStall = std::chrono::hours(2);
inline constexpr int kLastRound = 3; // from here on only what breaks normal use is fixed

[[nodiscard]] Decision decide(const PrFacts& facts, TimePoint now);

// The same past what the user let pass: what its checks say, or its reviews. Checks that only still
// run are no red ones, and are waited for.
struct Past {
    Decision left; // green: nothing else is in the way of the merge but a rule of the branch
    // Each thing it goes past: "1 failed: test; 2 unresolved review thread(s)".
    std::string passed{};
    bool red = false; // a check is among them, so the head has no green to lose
};

[[nodiscard]] Past decide_past(PrFacts facts, TimePoint now, bool checks, bool reviews);

// ISO 8601 UTC as GitHub prints it ("2026-12-14T10:00:00Z", fractional seconds allowed).
[[nodiscard]] std::optional<TimePoint> parse_time(std::string_view iso);

// The pullRequest object of the status GraphQL query → facts. Missing optional branches are fine;
// a response without a pullRequest is an error.
[[nodiscard]] std::expected<PrFacts, std::string>
facts_from_json(const boost::json::value& pr, const config::Scrubber* known = nullptr);

// What a Commit of the GraphQL answer says about its checks and workflow runs, added to `facts`.
void read_commit(const boost::json::value& commit, PrFacts& facts);

// One statusCheckRollup context (a CheckRun or a StatusContext) as a Check.
[[nodiscard]] Check check_from_json(const boost::json::value& node);

// The pr status block: verdict · head · checks · failed jobs · mergeable · review · threads · url.
[[nodiscard]] std::string render_status(const PrFacts& facts, const Decision& decision);

} // namespace lol::tools::forge
