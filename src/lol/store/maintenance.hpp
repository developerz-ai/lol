#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/paths.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace lol::store {

struct JobResult {
    std::string job;
    std::string summary;        // what it did, for the log
    std::optional<Error> error; // shown once as a dim banner line; never blocks a session
};

// The daily jobs of docs/idea/07-storage.md § Auto maintenance. The app runs them in the
// background on the first start after kv.maintenance_at is over 24 h old. Every job is
// idempotent, safe on an empty DB, and deletes only inside ~/.lol, <repo>/tmp/lol/ and the lol
// cache dir: worktrees and branches are the user's to remove.
// A deleted session's directory under `~/.lol/snap/`: unlinks undo's records and the copies they
// name, then the directory when that left it empty. Whatever else is in it stays, and with a
// record that cannot be read all of it does. True = the directory is gone.
[[nodiscard]] Result<bool> remove_snapshots(const std::filesystem::path& dir);

class Maintenance {
public:
    static constexpr std::chrono::hours kEvery{24};
    static constexpr std::chrono::days kScratchAge{7};

    Maintenance(Db& db, Paths paths, Now now);

    // True when this process won the day's run: the stamp was older than 24 h and this process
    // moved it (compare-and-swap, so two starts at once run the jobs once).
    [[nodiscard]] Result<bool> claim();

    // Every job in order; a failing job does not stop the next.
    [[nodiscard]] std::vector<JobResult> run();

    // Latest-4 per repo; drops sessions whose repo dir (or cwd outside a repo) is gone.
    [[nodiscard]] Result<std::string> sessions();
    // Deletes ~/.lol/snap/<session>/ of deleted sessions.
    [[nodiscard]] Result<std::string> snapshots();
    // Deletes files older than 7 days in each known tmp/lol/ and the cache dir.
    [[nodiscard]] Result<std::string> scratch();
    // Deletes heavy_slots/heavy_queue rows whose pid is dead.
    [[nodiscard]] Result<std::string> heavy();
    // wal_checkpoint(TRUNCATE), optimize, VACUUM when over 25 % free pages.
    [[nodiscard]] Result<std::string> database();

private:
    [[nodiscard]] Result<std::vector<std::filesystem::path>> repos();
    Db* db_;
    Paths paths_;
    Now now_;
};

} // namespace lol::store
