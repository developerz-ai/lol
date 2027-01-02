#pragma once

#include <boost/json/array.hpp>
#include <boost/json/value.hpp>

#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The run's own PRs (plan 2026/12/18/101 slice 09 § 4): what each one is, what proved it and how
// far it got, from the `pr_write` and `pr` results of every agent of the run, never from what a
// model says. The judge queries exactly these PRs, compaction pins them, a hand-over names them.
namespace lol::agent {

// One review of a PR: a `task {role: "review"}` whose brief named it, ended. Information for the
// judge and status.yml, never a condition for `met`.
struct PrReview {
    std::string head_sha{};       // the head the reviewer saw; a later push makes it stale
    std::string reviewer_model{}; // provider/model
    int findings = 0;             // what it found
    int open = 0;                 // of those, still open when it ended

    bool operator==(const PrReview&) const = default;
};

// Two spellings of one commit: one is a prefix of the other, of at least 7 hex digits.
[[nodiscard]] bool same_commit(std::string_view a, std::string_view b);

struct PrEntry {
    int number = 0;
    std::string base{};     // the branch it merges into
    std::string head_sha{}; // its head as last seen
    // open | merged | closed; or `asked to merge`, by a shell line of an earlier lol.
    std::string state{};
    std::string gate_cmd{}; // the gate that last ran on its head, and its exit
    int gate_exit = -1;     // -1 = no gate seen
    std::string gate_sha{}; // the head the gate ran on; another head makes it stale
    std::string ci{};       // the `pr` verdict: green | pending | failing | threads | …
    int review_round = 0;   // how many review rounds it went through
    std::string merged_at{};
    std::vector<int> dependents{}; // PRs stacked on it
    std::vector<PrReview> reviews{};
    std::string url{}; // as gh or GitHub said it
    std::string by{};  // the agent that opened it; empty: nobody of this run, or not known
    // An open one that lol watches for a person's review (15 § 3b). Not stored: the watch tells.
    bool in_review = false;
    // When upsert() saw it turn `merged`, to hold against CommandRecord::at. Not stored: whatever a
    // later lol runs comes after it anyway.
    std::chrono::steady_clock::time_point merged_here{};

    bool operator==(const PrEntry&) const = default;
};

// Its state in words: `waits for review` for an open one that does.
[[nodiscard]] std::string_view state_shown(const PrEntry& entry);

// One line: `#12 merged base=main head=abc1234 gate="bin/check"→0 ci=green round=2 merged=…
// deps=#13,#14 reviews=1 (…)`; a gate that ran on another head than the current one says
// `(stale: ran on <sha>)`. Used by compaction pins, the hand-over, the judge.
[[nodiscard]] std::string ledger_line(const PrEntry& entry);

// Thread-safe: every agent of a run writes to it from its own strand.
class PrLedger {
public:
    // Merges `entry` into the one with its number: a set field wins over an unset one (an empty
    // string, gate_exit -1, review_round 0), dependents and reviews are unioned; `merged` is final.
    // A PR that turns `merged` calls the on_merged callback once, outside the lock.
    void upsert(const PrEntry& entry);
    // Whether the PR waits for a person's review; nothing for one that is not in here.
    void note_review(int number, bool waits);
    [[nodiscard]] std::vector<PrEntry> entries() const; // by number
    [[nodiscard]] std::optional<PrEntry> find(int number) const;
    [[nodiscard]] std::vector<std::string> lines() const; // ledger_line() of each
    [[nodiscard]] std::size_t size() const;
    // A run that starts over (empty), or goes on from what it stored.
    void reset(std::vector<PrEntry> entries = {});
    // Called once per PR that becomes merged (the hand-over at every merge).
    void set_on_merged(std::function<void(const PrEntry&)> on_merged);

private:
    mutable std::mutex mu_;
    std::vector<PrEntry> entries_; // sorted by number
    std::function<void(const PrEntry&)> on_merged_;
};

// For sessions.run_json (`prs`), and back. What does not parse is left out.
[[nodiscard]] boost::json::array to_json(const std::vector<PrEntry>& entries);
[[nodiscard]] std::vector<PrEntry> pr_entries_from(const boost::json::value& json);

// The `pr` tool's status text (`verdict: green — …\npr: #12 (OPEN) url\nhead: abc…`) → the
// entry it shows; nullopt when it shows none.
[[nodiscard]] std::optional<PrEntry> pr_entry_of_status(std::string_view text);

} // namespace lol::agent
