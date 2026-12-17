#pragma once

// The PR verdict (contracts § 3b): one word the agent acts on, decided by a pure function over the
// facts one GraphQL call gathered. Table-tested in tests/forge_verdict_test.cpp.

#include <boost/json/value.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::forge {

using TimePoint = std::chrono::system_clock::time_point;

enum class Verdict : std::uint8_t {
    green,       // every check passed, mergeable, no open threads
    pending,     // checks still running (or GitHub still computing mergeability)
    failing,     // a check failed: fix the code
    infra,       // every failed job recorded zero steps: never ran; re-run once, no fix attempt
    threads,     // unresolved review threads
    unmergeable, // conflicts, behind, blocked by rules, draft
    unreviewed,  // green but for the review of a bot that will not come: lol reviews by itself
    stalled,     // no checks for 15 min, or pending for more than 2 h
    billing,     // a check annotation names a billing/account lock: a money stop
};

[[nodiscard]] std::string_view to_string(Verdict v) noexcept;

enum class CheckState : std::uint8_t { pending, success, failure, skipped };

struct Check {
    std::string name;
    CheckState state = CheckState::pending;
    std::string conclusion; // GitHub's word (SUCCESS, FAILURE, TIMED_OUT, …), for display
    std::optional<TimePoint> started;
    std::optional<TimePoint> completed;
    int steps = -1; // recorded steps of a job; -1 = unknown (a status context)
    std::vector<std::string> annotations;
    std::int64_t run_id = 0; // workflow run (for `gh run rerun`)
    std::int64_t job_id = 0; // check run databaseId = Actions job id (for its log)
    std::string app;         // slug of the GitHub App that posted it, also of a status context
    std::string title;       // its own summary line ("Review rate limited")
};

// A review bot that takes part in this PR (contracts § 3b): its absence means "not yet", never "not
// here", until it says that it will not review. People are review_decision's business.
struct Reviewer {
    std::string login;
    std::string evidence;       // why its review is expected, for the reason line
    bool reviewed_head = false; // it has done its part
    std::string refused{};      // its own words, when it said that it will not
    bool absent = false;        // it let an earlier head of this PR pass: not waited for again
};

// A bot without a check of its own that reviewed or commented on most of the last merged PRs, the
// last of them `pr`, and not yet on this one. Its words there must say whether it reviews:
// coverage, preview and approval bots do not.
struct Commenter {
    std::string login;
    std::int64_t pr = 0;
    std::string evidence;
};

struct PrFacts {
    std::int64_t number = 0;
    std::string url;
    std::string state; // OPEN, MERGED, CLOSED
    std::string head_sha;
    std::string base_ref;     // the branch it merges into
    bool merge_queue = false; // the base has a merge queue: it builds on the base's tip itself
    std::string mergeable;    // MERGEABLE, CONFLICTING, UNKNOWN
    std::string merge_state;  // mergeStateStatus: CLEAN, BEHIND, BLOCKED, DIRTY, DRAFT, …
    std::string review_decision;
    bool draft = false;
    std::optional<TimePoint> opened;
    std::optional<TimePoint> head_committed;
    std::optional<TimePoint>
        head_seen;                  // when lol first saw this head; the stall clocks run from it
    bool checks_incomplete = false; // more contexts than the first page held (fetch_status pages)
    std::string checks_cursor;      // where the next page of contexts starts
    std::vector<Check> checks;
    int unresolved_threads = 0;
    std::vector<Reviewer> reviewers;
    std::vector<std::string> bots_on_head; // every bot whose latest review is of this head
    std::vector<std::string> bots_here;    // every bot that reviewed or commented on the PR
    std::vector<std::pair<std::string, std::string>> refusals; // bot → how it said it will not
    int review_rounds = 0;                    // heads of this PR that bots reviewed
    std::map<std::string, std::string> spoke; // bots that wrote here of a review still to come or
                                              // refused, and what they said
    std::set<std::string> outside;            // who said something outside threads
    std::vector<std::string> changed;         // the paths it changes; empty when not all were read
};

struct Decision {
    Verdict verdict = Verdict::pending;
    std::string reason; // one line: why this verdict
    // Non-empty: everything else is green and only the reviews of these bots ("a, b") are missing.
    std::string missing_reviews{};
    std::vector<std::string> missing{}; // the same, one by one
};

inline constexpr auto kNoChecksStall = std::chrono::minutes(15);
inline constexpr auto kNoReviewStall = std::chrono::minutes(15);   // after the last check finished
inline constexpr auto kSlowReviewStall = std::chrono::minutes(30); // when its own check runs
inline constexpr std::size_t kHistory = 5;
inline constexpr auto kPendingStall = std::chrono::hours(2);
inline constexpr int kLastRound = 3; // from here on only what breaks normal use is fixed

[[nodiscard]] Decision decide(const PrFacts& facts, TimePoint now);

// ISO 8601 UTC as GitHub prints it ("2026-12-14T10:00:00Z", fractional seconds allowed).
[[nodiscard]] std::optional<TimePoint> parse_time(std::string_view iso);

// The pullRequest object of the status GraphQL query → facts. Missing optional branches are fine;
// a response without a pullRequest is an error.
[[nodiscard]] std::expected<PrFacts, std::string> facts_from_json(const boost::json::value& pr);

// Adds the review bots that take part in more than half of the kHistory PRs merged last (`merged`:
// their nodes, any order): on a new PR that history is the only sign one is still to come.
// `complete` is false when those PRs may not all be in the list: then any bot that reviewed one in
// it is expected, so evidence cut short never reads as green. Returns the bots without a check of
// their own: their words must say whether they review (expect_commenter).
[[nodiscard]] std::vector<Commenter>
expect_usual_reviewers(PrFacts& facts, const boost::json::value& merged, bool complete);
void expect_commenter(PrFacts& facts, const Commenter& bot);

// One statusCheckRollup context (a CheckRun or a StatusContext) as a Check.
[[nodiscard]] Check check_from_json(const boost::json::value& node);

// The pr status block: verdict · head · checks · failed jobs · mergeable · review · threads · url.
[[nodiscard]] std::string render_status(const PrFacts& facts, const Decision& decision);

} // namespace lol::tools::forge
