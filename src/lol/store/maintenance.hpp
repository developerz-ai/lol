#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/paths.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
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
// background, whenever kv.maintenance_at is over 24 h old: at start and every
// 24 h while lol lives. Every job is idempotent, safe on an empty DB, and deletes only inside
// ~/.lol, <repo>/tmp/lol/, the lol cache dir and /tmp/lol-<uid>/scratchpad/. Merged worktrees and
// the copies of databases are the app's to prune, after these jobs (app::maintenance_task).
class Maintenance {
public:
    static constexpr std::chrono::hours kEvery{24};
    static constexpr std::chrono::days kScratchAge{7};
    // A scratchpad its lol did not delete (a kill -9, a crash) goes after this, unless its
    // session is open again.
    static constexpr std::chrono::days kScratchpadAge{1};
    // A session whose directory is gone (and whose parent is there) stays this long unused: the
    // repo may have moved, and nobody has started lol in its new place yet (places::adopt).
    static constexpr std::chrono::days kGoneKept{30};
    // A smaller lol.db keeps its free pages: the next sessions use them.
    static constexpr std::int64_t kShrinkFrom = std::int64_t{64} << 20U;

    // `shrink_from`: the size in bytes below which database() gives no space back (tests pass 0).
    Maintenance(Db& db, Paths paths, Now now, std::int64_t shrink_from = kShrinkFrom);

    // True when this process won the day's run: the stamp was older than 24 h and this process
    // moved it (compare-and-swap, so two starts at once run the jobs once).
    [[nodiscard]] Result<bool> claim();

    // Gives back the day's run this object claimed, after a stop cut it short: the stamp is what
    // it was, so the next start runs every job again. False when there is nothing to give back,
    // or another process moved the stamp since.
    [[nodiscard]] Result<bool> unclaim();

    // Every job in order that has not finished in the last 24 h (each stamps
    // kv.maintenance_at.<job>); a failing job does not stop the next. A stop request ends the run
    // between jobs, and interrupts a statement in flight (a VACUUM of a big lol.db) at once: the
    // jobs left out are not in the report, the interrupted one reports Code::interrupted.
    // `quietly` runs the jobs that walk directories, where they can go last in line (a thread at
    // low priority), and returns when each is done; empty: here. Never one that writes lol.db: the
    // scheduler may park such a thread in the middle of a write, with every save waiting for it.
    using Quietly = std::function<void(const std::function<void()>& job)>;
    [[nodiscard]] std::vector<JobResult> run(const std::stop_token& stop = {},
                                             const Quietly& quietly = {});

    // Retention per repo (the week's, then the latest 4; unfinished judged runs of the last 14 days
    // aside); drops sessions unused for 30 days whose repo dir (or cwd outside a repo) is gone
    // while its parent is there. Notes which directory each of the others is (places::note).
    [[nodiscard]] Result<std::string> sessions();
    // Deletes files older than 7 days in each known tmp/lol/ and the cache dir, except what a live
    // session (one a lol holds open) names in its messages: a spill its model may still read.
    [[nodiscard]] Result<std::string> scratch();
    // Deletes this home's scratchpads (Paths::scratchpads) older than a day whose session no lol
    // holds: what a lol killed or crashed left. Only when lol-<uid> and the root are real dirs of
    // ours, each through an opened fd (config::remove_dir), kSweepDepth deep; the summary names
    // each pad that could not wholly go ("scratchpad <name>: N entries left").
    [[nodiscard]] Result<std::string> scratchpads();
    // Deletes heavy_slots/heavy_queue rows whose pid is dead.
    [[nodiscard]] Result<std::string> heavy();
    // wal_checkpoint(TRUNCATE), no statistics, no lists in a format that a newer one replaced. With
    // over 25 % free pages in a file of at least `shrink_from` bytes it gives them back to the
    // disk, in steps, whoever else is at work. One that a lol before v1.21 made has to be rewritten
    // whole first (VACUUM): only while no other lol holds a session open, and with room for it.
    [[nodiscard]] Result<std::string> database();

private:
    [[nodiscard]] Result<std::vector<std::filesystem::path>> repos();
    // Whether the job stamped `key` finished at or after `since` (and not in the future).
    [[nodiscard]] bool done_since(const std::string& key, TimePoint since);
    // Whether a lol other than this process holds a session open (or that cannot be told).
    [[nodiscard]] bool another_lol_live();
    // Gives `free` pages back to the disk; what it did, for the report.
    [[nodiscard]] Result<std::string> give_back(std::int64_t free);
    // Takes the files out of `old`, found in `dirs`, that an open session's messages name.
    [[nodiscard]] Result<void>
    spare_referenced(const std::vector<std::filesystem::path>& dirs,
                     std::multimap<std::string, std::filesystem::path, std::less<>>& old);
    Db* db_;
    Paths paths_;

    struct Claim {
        std::string previous; // the stamp before ours; "0" when there was none
        std::string stamped;
    };

    Now now_;
    std::int64_t shrink_from_;
    std::stop_token stop_;         // run()'s, while it runs
    std::optional<Claim> claimed_; // set by a claim() this object won
};

} // namespace lol::store
