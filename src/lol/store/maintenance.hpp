#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/paths.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <vector>

namespace lol::store {

struct JobResult {
    std::string job;
    std::string summary;        // what it did, for the log
    std::optional<Error> error; // shown once as a dim banner line; never blocks a session
};

// The daily jobs of docs/idea/07-storage.md § Auto maintenance. The app runs them in the
// background, at idle priority, whenever kv.maintenance_at is over 24 h old: at start and every
// 24 h while lol lives. Every job is idempotent, safe on an empty DB, and deletes only inside
// ~/.lol, <repo>/tmp/lol/ and the lol cache dir. Merged worktrees are the app's to prune
// (app::prune_merged_worktrees, after these jobs): the store knows no git.
class Maintenance {
public:
    static constexpr std::chrono::hours kEvery{24};
    static constexpr std::chrono::days kScratchAge{7};

    Maintenance(Db& db, Paths paths, Now now);

    // True when this process won the day's run: the stamp was older than 24 h and this process
    // moved it (compare-and-swap, so two starts at once run the jobs once).
    [[nodiscard]] Result<bool> claim();

    // Gives back the day's run this object claimed, after a stop cut it short: the stamp is what
    // it was, so the next start runs every job again. False when there is nothing to give back,
    // or another process moved the stamp since.
    [[nodiscard]] Result<bool> unclaim();

    // Every job in order; a failing job does not stop the next. A stop request ends the run
    // between jobs, and interrupts a statement in flight (a VACUUM of a big lol.db) at once: the
    // jobs left out are not in the report, the interrupted one reports Code::interrupted.
    [[nodiscard]] std::vector<JobResult> run(const std::stop_token& stop = {});

    // Latest-4 per repo (unfinished judged runs of the last 14 days aside); drops sessions whose
    // repo dir (or cwd outside a repo) is gone.
    [[nodiscard]] Result<std::string> sessions();
    // Deletes files older than 7 days in each known tmp/lol/ and the cache dir, except what a live
    // session (one a lol holds open) names in its messages: a spill its model may still read.
    [[nodiscard]] Result<std::string> scratch();
    // Deletes heavy_slots/heavy_queue rows whose pid is dead.
    [[nodiscard]] Result<std::string> heavy();
    // wal_checkpoint(TRUNCATE), optimize, VACUUM when over 25 % free pages.
    [[nodiscard]] Result<std::string> database();

private:
    [[nodiscard]] Result<std::vector<std::filesystem::path>> repos();
    [[nodiscard]] Result<std::set<std::string, std::less<>>>
    referenced(const std::vector<std::filesystem::path>& dirs);
    Db* db_;
    Paths paths_;

    struct Claim {
        std::string previous; // the stamp before ours; "0" when there was none
        std::string stamped;
    };

    Now now_;
    std::stop_token stop_;         // run()'s, while it runs
    std::optional<Claim> claimed_; // set by a claim() this object won
};

} // namespace lol::store
