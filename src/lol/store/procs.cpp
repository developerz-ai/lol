#include "lol/store/procs.hpp"

#include "lol/store/sql.hpp"

#include <cerrno>
#include <csignal>

namespace lol::store::procs {

using detail::guard;

namespace {

// A process group with any member left. The kernel never hands out a pid still in use as a
// pgid, so a live group is the recorded one even after its leader exited.
bool group_alive(pid_t pgid) {
    return pgid > 1 && (::kill(-pgid, 0) == 0 || errno == EPERM);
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

Result<std::vector<Proc>> orphans(Db& db) {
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
                if (alive(p.owner)) {
                    continue;
                }
                if (alive(p.child) || group_alive(p.pgid)) {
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
