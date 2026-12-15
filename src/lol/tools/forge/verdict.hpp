#pragma once

// The PR verdict (contracts § 3b): one word the agent acts on, decided by a pure function over the
// facts one GraphQL call gathered. Table-tested in tests/forge_verdict_test.cpp.

#include <boost/json/value.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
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
    stalled,     // no checks registered for 15 min, or pending for more than 2 h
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
};

struct PrFacts {
    std::int64_t number = 0;
    std::string url;
    std::string state; // OPEN, MERGED, CLOSED
    std::string head_sha;
    std::string mergeable;   // MERGEABLE, CONFLICTING, UNKNOWN
    std::string merge_state; // mergeStateStatus: CLEAN, BEHIND, BLOCKED, DIRTY, DRAFT, …
    std::string review_decision;
    bool draft = false;
    std::optional<TimePoint> head_committed;
    std::optional<TimePoint>
        head_seen;                  // when lol first saw this head; the stall clocks run from it
    bool checks_incomplete = false; // more contexts than the first page held (fetch_status pages)
    std::string checks_cursor;      // where the next page of contexts starts
    std::vector<Check> checks;
    int unresolved_threads = 0;
};

struct Decision {
    Verdict verdict = Verdict::pending;
    std::string reason; // one line: why this verdict
};

inline constexpr auto kNoChecksStall = std::chrono::minutes(15);
inline constexpr auto kPendingStall = std::chrono::hours(2);

[[nodiscard]] Decision decide(const PrFacts& facts, TimePoint now);

// ISO 8601 UTC as GitHub prints it ("2026-12-14T10:00:00Z", fractional seconds allowed).
[[nodiscard]] std::optional<TimePoint> parse_time(std::string_view iso);

// The pullRequest object of the status GraphQL query → facts. Missing optional branches are fine;
// a response without a pullRequest is an error.
[[nodiscard]] std::expected<PrFacts, std::string> facts_from_json(const boost::json::value& pr);

// One statusCheckRollup context (a CheckRun or a StatusContext) as a Check.
[[nodiscard]] Check check_from_json(const boost::json::value& node);

// The pr status block: verdict · head · checks · failed jobs · mergeable · review · threads · url.
[[nodiscard]] std::string render_status(const PrFacts& facts, const Decision& decision);

} // namespace lol::tools::forge
