#include "lol/store/heavy.hpp"

#include "lol/store/sql.hpp"

#include <unistd.h>

#include <algorithm>
#include <format>
#include <mutex>
#include <set>
#include <string>
#include <utility>

namespace lol::store::heavy {

using detail::guard;

int slots_for(unsigned cores, std::uint64_t ram_bytes) {
    constexpr std::uint64_t kGiB = 1024ULL * 1024ULL * 1024ULL;
    const std::uint64_t ram_gb = ram_bytes / kGiB;
    const auto by_cores = static_cast<std::int64_t>(cores / 4);
    const auto by_ram = ram_gb > 4 ? static_cast<std::int64_t>((ram_gb - 4) / 8) : 0;
    return static_cast<int>(std::max<std::int64_t>(1, std::min(by_cores, by_ram)));
}

int small_slots_for(unsigned cores, std::uint64_t ram_bytes) {
    constexpr std::uint64_t kGiB = 1024ULL * 1024ULL * 1024ULL;
    const std::uint64_t ram_gb = ram_bytes / kGiB;
    const auto by_cores = static_cast<std::int64_t>(cores / 2);
    const auto by_ram = ram_gb > 4 ? static_cast<std::int64_t>((ram_gb - 4) / 2) : 0;
    return static_cast<int>(std::max<std::int64_t>(2, std::min(by_cores, by_ram)));
}

namespace {

int for_this_machine(int (*rule)(unsigned, std::uint64_t), int fallback) {
    const long cores = sysconf(_SC_NPROCESSORS_ONLN);
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long page_size = sysconf(_SC_PAGE_SIZE);
    if (cores <= 0 || pages <= 0 || page_size <= 0) {
        return fallback;
    }
    return rule(static_cast<unsigned>(cores),
                static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(page_size));
}

} // namespace

int machine_slots() {
    return for_this_machine(slots_for, 1);
}

int machine_small_slots() {
    return for_this_machine(small_slots_for, 2);
}

namespace {

// Rows this process could not delete when it let go of them: the disk was full, or a lock outlasted
// the wait. The process lives on, so to every sweep they look held; its own next one frees them.
class LetGo {
public:
    void add(const Db& db, std::string_view table, std::int64_t id) {
        const std::scoped_lock lock(mutex_);
        rows_.insert(key(db, table, id));
    }

    // SQLite gives a deleted row's id to a later one: that one is held. Whether it was here.
    bool taken(const Db& db, std::string_view table, std::int64_t id) {
        const std::scoped_lock lock(mutex_);
        return rows_.erase(key(db, table, id)) > 0;
    }

    [[nodiscard]] bool has(const Db& db, std::string_view table, std::int64_t id) {
        const std::scoped_lock lock(mutex_);
        return rows_.contains(key(db, table, id));
    }

private:
    static std::string key(const Db& db, std::string_view table, std::int64_t id) {
        return std::format("{}|{}|{}", db.path().string(), table, id);
    }

    std::mutex mutex_;
    std::set<std::string> rows_;
};

LetGo& let_go() {
    static LetGo rows;
    return rows;
}

// Runs inside the caller's transaction. Only this host's rows: a home shared over NFS must not
// let one machine sweep another's live pids.
int sweep_in_txn(Db& db, const std::string& host) {
    int swept = 0;
    const pid_t me = ::getpid();
    for (const std::string_view table : {"heavy_slots", "heavy_queue"}) {
        std::vector<std::int64_t> dead;
        {
            auto q = db.stmt(table == "heavy_slots"
                                 ? "SELECT id, pid, pid_start FROM heavy_slots WHERE host = ?"
                                 : "SELECT id, pid, pid_start FROM heavy_queue WHERE host = ?");
            q->bind(1, host);
            while (q->executeStep()) {
                const ProcessId owner{.pid = static_cast<pid_t>(q->getColumn(1).getInt64()),
                                      .start =
                                          static_cast<std::uint64_t>(q->getColumn(2).getInt64())};
                const auto id = q->getColumn(0).getInt64();
                if (!alive(owner) || (owner.pid == me && let_go().has(db, table, id))) {
                    dead.push_back(id);
                }
            }
        }
        for (const std::int64_t id : dead) {
            auto del = db.stmt(table == "heavy_slots" ? "DELETE FROM heavy_slots WHERE id = ?"
                                                      : "DELETE FROM heavy_queue WHERE id = ?");
            del->bind(1, id);
            swept += del->exec();
        }
    }
    return swept;
}

// A row of `SELECT id, pid, pid_start, repo, cmd, started_at FROM heavy_slots`.
Holder holder_of(SQLite::Statement& row) {
    return {
        .id = row.getColumn(0).getInt64(),
        .process = ProcessId{.pid = static_cast<pid_t>(row.getColumn(1).getInt64()),
                             .start = static_cast<std::uint64_t>(row.getColumn(2).getInt64())},
        .repo = row.getColumn(3).getString(),
        .cmd = row.getColumn(4).getString(),
        .started_at = from_ms(row.getColumn(5).getInt64()),
    };
}

} // namespace

Slot::Slot(Db& db, std::int64_t id) : db_(&db), id_(id) {
}

Slot::Slot(Slot&& other) noexcept : db_(std::exchange(other.db_, nullptr)), id_(other.id_) {
}

Slot::~Slot() {
    if (db_ == nullptr) {
        return;
    }
    const auto deleted = guard([&] {
        auto q = db_->stmt("DELETE FROM heavy_slots WHERE id = ?");
        q->bind(1, id_);
        q->exec();
    });
    if (!deleted) {
        let_go().add(*db_, "heavy_slots", id_);
    }
}

Ticket::Ticket(Db& db, std::int64_t id, int slots, Request request)
    : db_(&db), id_(id), slots_(slots), request_(std::move(request)) {
}

Ticket::Ticket(Ticket&& other) noexcept
    : db_(std::exchange(other.db_, nullptr))
    , id_(std::exchange(other.id_, 0))
    , slots_(other.slots_)
    , request_(std::move(other.request_)) {
}

Ticket::~Ticket() {
    if (db_ == nullptr || id_ == 0) {
        return;
    }
    const auto deleted = guard([&] {
        auto q = db_->stmt("DELETE FROM heavy_queue WHERE id = ?");
        q->bind(1, id_);
        q->exec();
    });
    if (!deleted) {
        let_go().add(*db_, "heavy_queue", id_);
    }
}

Result<Ticket> Ticket::enqueue(Db& db, const Request& request, int slots, TimePoint now) {
    const ProcessId me = self();
    auto id = guard([&] {
        auto q = db.stmt("INSERT INTO heavy_queue (pid, pid_start, host, repo, cmd, requested_at,"
                         " pool) VALUES (?, ?, ?, ?, ?, ?, ?)");
        q->bind(1, static_cast<std::int64_t>(me.pid));
        q->bind(2, static_cast<std::int64_t>(me.start));
        q->bind(3, hostname());
        q->bind(4, request.repo);
        q->bind(5, request.cmd);
        q->bind(6, to_ms(now));
        q->bind(7, request.pool);
        q->exec();
        return db.raw().getLastInsertRowid();
    });
    if (!id) {
        return std::unexpected(id.error());
    }
    return Ticket(db, *id, std::max(1, slots), request);
}

Result<std::optional<Slot>> Ticket::try_take(TimePoint now) {
    if (db_ == nullptr || id_ == 0) {
        return fail(Code::invalid, "heavy ticket already used");
    }
    auto txn = Txn::begin(*db_); // BEGIN IMMEDIATE: one process decides at a time
    if (!txn) {
        return std::unexpected(txn.error());
    }
    const std::string host = hostname();
    auto taken = guard([&]() -> Result<std::optional<std::int64_t>> {
        sweep_in_txn(*db_, host);
        auto count = db_->stmt(
            "SELECT (SELECT COUNT(*) FROM heavy_slots WHERE host = ?1 AND pool = ?3),"
            " (SELECT COUNT(*) FROM heavy_queue WHERE host = ?1 AND pool = ?3 AND id < ?2),"
            " (SELECT COUNT(*) FROM heavy_queue WHERE id = ?2)");
        count->bind(1, host);
        count->bind(2, id_);
        count->bind(3, request_.pool);
        count->executeStep();
        const auto running = count->getColumn(0).getInt64();
        const auto queued_ahead = count->getColumn(1).getInt64();
        if (count->getColumn(2).getInt64() == 0) {
            return fail(Code::not_found, std::format("heavy ticket {} left the queue", id_));
        }
        if (running + queued_ahead >= slots_) {
            return std::nullopt;
        }
        auto leave = db_->stmt("DELETE FROM heavy_queue WHERE id = ?");
        leave->bind(1, id_);
        leave->exec();
        const ProcessId me = self();
        auto hold = db_->stmt("INSERT INTO heavy_slots (pid, pid_start, host, repo, cmd,"
                              " started_at, pool) VALUES (?, ?, ?, ?, ?, ?, ?)");
        hold->bind(1, static_cast<std::int64_t>(me.pid));
        hold->bind(2, static_cast<std::int64_t>(me.start));
        hold->bind(3, host);
        hold->bind(4, request_.repo);
        hold->bind(5, request_.cmd);
        hold->bind(6, to_ms(now));
        hold->bind(7, request_.pool);
        hold->exec();
        return db_->raw().getLastInsertRowid();
    });
    if (!taken) {
        return std::unexpected(taken.error());
    }
    const std::optional<std::int64_t> slot_id = *taken;
    const bool reused = slot_id && let_go().taken(*db_, "heavy_slots", *slot_id);
    if (auto committed = txn->commit(); !committed) {
        if (reused) {
            let_go().add(*db_, "heavy_slots", *slot_id); // the row it was is back
        }
        return std::unexpected(committed.error());
    }
    if (!slot_id) {
        return std::nullopt;
    }
    id_ = 0;
    return Slot(*db_, *slot_id);
}

Result<int> Ticket::ahead() {
    if (db_ == nullptr || id_ == 0) {
        return fail(Code::invalid, "heavy ticket already used");
    }
    return guard([&] {
        auto q =
            db_->stmt("SELECT COUNT(*) FROM heavy_queue WHERE host = ? AND pool = ? AND id < ?");
        q->bind(1, hostname());
        q->bind(2, request_.pool);
        q->bind(3, id_);
        q->executeStep();
        return q->getColumn(0).getInt();
    });
}

Result<std::optional<Holder>> Ticket::held_by() {
    if (db_ == nullptr || id_ == 0) {
        return fail(Code::invalid, "heavy ticket already used");
    }
    return guard([&]() -> std::optional<Holder> {
        auto q = db_->stmt("SELECT id, pid, pid_start, repo, cmd, started_at FROM heavy_slots"
                           " WHERE host = ? AND pool = ? ORDER BY id LIMIT 1");
        q->bind(1, hostname());
        q->bind(2, request_.pool);
        return q->executeStep() ? std::optional(holder_of(*q)) : std::nullopt;
    });
}

Result<int> sweep(Db& db) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto swept = guard([&] { return sweep_in_txn(db, hostname()); });
    if (!swept) {
        return swept;
    }
    if (auto committed = txn->commit(); !committed) {
        return std::unexpected(committed.error());
    }
    return swept;
}

Result<std::vector<Holder>> holders(Db& db) {
    return guard([&] {
        auto q = db.stmt("SELECT id, pid, pid_start, repo, cmd, started_at FROM heavy_slots"
                         " WHERE host = ? ORDER BY id");
        q->bind(1, hostname());
        std::vector<Holder> out;
        while (q->executeStep()) {
            out.push_back(holder_of(*q));
        }
        return out;
    });
}

} // namespace lol::store::heavy
