#include "lol/store/procs.hpp"

#include "lol/os/process.hpp"
#include "lol/store/sql.hpp"

#include <cerrno>
#include <csignal>
#include <cstdint>

namespace lol::store::procs {

using detail::guard;

namespace {

enum class Group : std::uint8_t {
    gone,  // nothing of it runs: the row is settled
    ours,  // the recorded group still runs: reap it
    other, // the number now names someone else's group: settle the row, never signal it
};

// What the recorded group is now, with what is left of its session (`timeout` makes a group of its
// own there). The kernel never hands out a pid still in use as a pgid or a session, so within one
// boot a live one whose leader is gone or still the recorded one is the recorded one. A leader with
// another start time is a new process that took the number after the group ended; EPERM is another
// user's group, which no lol of ours started.
Group group_of(const Proc& p, TimePoint booted) {
    if (p.pgid <= 1 || p.child.start == 0 || p.started_at < booted) {
        return Group::other;
    }
    if (const auto leader = start_time(p.pgid);
        leader && *leader != p.child.start && p.child.pid == p.pgid) {
        return Group::other;
    }
    const bool signalled = ::kill(-p.pgid, 0) == 0;
    // macOS answers so for a group of zombies alone, too.
    if (!signalled && errno == EPERM && os::group_runs(p.pgid)) {
        return Group::other;
    }
    // What answers may be zombies alone, which nobody has to end.
    const bool runs =
        alive(p.child) || (signalled && os::group_runs(p.pgid)) || !os::session_of(p.pgid).empty();
    return runs ? Group::ours : Group::gone;
}

} // namespace

Result<std::int64_t> record(Db& db,
                            const ProcessId& owner,
                            pid_t pgid,
                            const ProcessId& child,
                            std::string_view cmd,
                            TimePoint now) {
    return guard([&] {
        auto q = db.stmt("INSERT INTO procs (owner_pid, owner_start, host, pgid, pid, pid_start,"
                         " cmd, started_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
        q->bind(1, static_cast<std::int64_t>(owner.pid));
        q->bind(2, static_cast<std::int64_t>(owner.start));
        q->bind(3, hostname());
        q->bind(4, static_cast<std::int64_t>(pgid));
        q->bind(5, static_cast<std::int64_t>(child.pid));
        q->bind(6, static_cast<std::int64_t>(child.start));
        q->bind(7, std::string(cmd));
        q->bind(8, to_ms(now));
        q->exec();
        return db.raw().getLastInsertRowid();
    });
}

Result<void> forget(Db& db, std::int64_t id) {
    return guard([&] {
        auto q = db.stmt("DELETE FROM procs WHERE id = ?");
        q->bind(1, id);
        q->exec();
    });
}

Result<std::vector<Proc>> orphans(Db& db, TimePoint booted) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto found = guard([&] {
        std::vector<Proc> live;
        std::vector<std::int64_t> settled;
        {
            auto q = db.stmt("SELECT id, owner_pid, owner_start, pgid, pid, pid_start, cmd,"
                             " started_at FROM procs WHERE host = ? ORDER BY id");
            q->bind(1, hostname());
            while (q->executeStep()) {
                Proc p{
                    .id = q->getColumn(0).getInt64(),
                    .owner = {.pid = static_cast<pid_t>(q->getColumn(1).getInt64()),
                              .start = static_cast<std::uint64_t>(q->getColumn(2).getInt64())},
                    .pgid = static_cast<pid_t>(q->getColumn(3).getInt64()),
                    .child = {.pid = static_cast<pid_t>(q->getColumn(4).getInt64()),
                              .start = static_cast<std::uint64_t>(q->getColumn(5).getInt64())},
                    .cmd = q->getColumn(6).getString(),
                    .started_at = from_ms(q->getColumn(7).getInt64()),
                };
                // An owner that runs, in this boot, still owns its group.
                if (p.started_at >= booted && alive(p.owner)) {
                    continue;
                }
                if (group_of(p, booted) == Group::ours) {
                    live.push_back(std::move(p));
                } else {
                    settled.push_back(p.id);
                }
            }
        }
        for (const std::int64_t id : settled) {
            auto del = db.stmt("DELETE FROM procs WHERE id = ?");
            del->bind(1, id);
            del->exec();
        }
        return live;
    });
    if (!found) {
        return found;
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return found;
}

} // namespace lol::store::procs
