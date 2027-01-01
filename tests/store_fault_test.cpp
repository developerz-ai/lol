// Every write of the store on a disk that gives out: at each row it changes, at its commit, and
// when another lol holds the write lock. It says so, and lol.db is what it was: a session's
// messages, its bill and its place in a queue are never half of one thing and half of the next.

#include "lol/store/db.hpp"
#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/typed.hpp"
#include "lol/store/usage.hpp"

#include "support/store_fakes.hpp"
#include <sqlite3.h>

#include <SQLiteCpp/SQLiteCpp.h>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace lol::store;
using lol::store::test::FakeClock;
using lol::store::test::TempDir;

namespace {

std::vector<std::string> tables(Db& db) {
    std::vector<std::string> out;
    SQLite::Statement q(db.raw(),
                        "SELECT name FROM main.sqlite_master WHERE type = 'table'"
                        " AND name NOT LIKE 'sqlite_%' ORDER BY name");
    while (q.executeStep()) {
        out.push_back(q.getColumn(0).getString());
    }
    return out;
}

// Every row of every table.
std::string all_of(Db& db) {
    std::string out;
    for (const auto& table : tables(db)) {
        out += table + "\n";
        SQLite::Statement q(db.raw(), std::format("SELECT * FROM main.{}", table));
        while (q.executeStep()) {
            for (int i = 0; i < q.getColumnCount(); ++i) {
                out += q.getColumn(i).getString() + "|";
            }
            out += "\n";
        }
    }
    return out;
}

// A connection whose writes fail at a chosen row, or whose next commit does. Ends before its Db.
class Fault {
public:
    explicit Fault(Db& db) : handle_(db.raw().getHandle()) {
        REQUIRE(sqlite3_create_function(
                    handle_, "gives_out", 0, SQLITE_UTF8, this, &Fault::row, nullptr, nullptr) ==
                SQLITE_OK);
        for (const auto& table : tables(db)) {
            for (const auto* const event : {"INSERT", "UPDATE", "DELETE"}) {
                db.raw().exec(std::format("CREATE TEMP TRIGGER fault_{0}_{1} BEFORE {1} ON main.{0}"
                                          " WHEN gives_out() BEGIN SELECT RAISE(ABORT, 'the disk"
                                          " gave out'); END",
                                          table,
                                          event));
            }
        }
        sqlite3_commit_hook(handle_, &Fault::commit, this);
    }

    Fault(const Fault&) = delete;
    Fault& operator=(const Fault&) = delete;
    Fault(Fault&&) = delete;
    Fault& operator=(Fault&&) = delete;

    ~Fault() {
        sqlite3_commit_hook(handle_, nullptr, nullptr);
        rows_ = kNever;
    }

    void at_row(int n) {
        came_ = false;
        rows_ = n;
    }

    void at_commit() {
        came_ = false;
        commit_ = true;
    }

    [[nodiscard]] bool came() const { return came_; }

private:
    static constexpr int kNever = -1;

    static void row(sqlite3_context* context, int /*argc*/, sqlite3_value** /*argv*/) {
        auto& self = *static_cast<Fault*>(sqlite3_user_data(context));
        const bool now = self.rows_ == 0;
        self.rows_ = self.rows_ > 0 ? self.rows_ - 1 : kNever;
        self.came_ = self.came_ || now;
        sqlite3_result_int(context, now ? 1 : 0);
    }

    static int commit(void* self) {
        auto& fault = *static_cast<Fault*>(self);
        const bool now = std::exchange(fault.commit_, false);
        fault.came_ = fault.came_ || now;
        return now ? 1 : 0; // the commit becomes a rollback, and says so
    }

    sqlite3* handle_;
    int rows_ = kNever;
    bool commit_ = false;
    bool came_ = false;
};

// What the writes below work on: a session with a subagent, messages, an archive and a bill.
struct Seed {
    std::int64_t lead = 0;
    std::int64_t sub = 0;
    std::int64_t message = 0;
    std::int64_t unused = 0;
    std::int64_t old = 0;
};

UsageRow bill_of(std::int64_t id) {
    return {.session_id = id,
            .profile = "p",
            .provider = "x",
            .model = "m",
            .tokens = {.in = 1, .out = 2, .cached = 3},
            .cost_usd = 0.5};
}

Seed seed(Db& db, TimePoint now) {
    const auto long_ago = now - std::chrono::days{30};
    Seed out;
    out.old = sessions::create(db, {.cwd = "/old"}, long_ago).value().id;
    const auto say = [&](std::int64_t id, std::string_view text, TimePoint at) {
        return messages::append(db, id, {.role = "user", .content_json = std::string(text)}, at)
            .value();
    };
    say(out.old, R"("long ago")", long_ago);
    out.lead = sessions::create(db, {.cwd = "/r"}, now).value().id;
    out.sub = sessions::create(db, {.parent_id = out.lead, .cwd = "/r"}, now).value().id;
    say(out.lead, R"("one")", now);
    say(out.lead, R"("two")", now);
    REQUIRE(messages::clear(db, out.lead));
    say(out.lead, R"("a summary")", now);
    say(out.lead, R"("two")", now);
    out.message = say(out.lead, R"("three")", now);
    say(out.sub, R"("looked")", now);
    REQUIRE(usage::record(db, bill_of(out.old), long_ago));
    REQUIRE(usage::record(db, bill_of(out.lead), now));
    REQUIRE(usage::record(db, bill_of(out.sub), now));
    REQUIRE(typed::add(db, out.lead, "/r", R"("a line")"));
    out.unused = sessions::create(db, {.cwd = "/r"}, now).value().id;
    REQUIRE(kv::set(db, "key", "old"));
    // Of processes that are gone: a slot, a place in the queue and a group.
    REQUIRE(db.exec(std::format(
        "INSERT INTO heavy_slots (pid, pid_start, host, repo, cmd, started_at, pool)"
        " VALUES (999999999, 1, '{0}', '/r', 'gone', 1, 'heavy');"
        "INSERT INTO procs (owner_pid, owner_start, host, pgid, pid, pid_start, cmd, started_at)"
        " VALUES (999999999, 1, '{0}', 999999999, 999999999, 1, 'gone', 1)",
        hostname())));
    return out;
}

} // namespace

TEST_CASE("store: a write that fails at any row, or at its commit, says so and changes nothing",
          "[store]") {
    const TempDir dir;
    const FakeClock clock;
    const auto now = clock.at();
    const auto locks = dir / "locks";
    Seed at;
    std::optional<heavy::Ticket> ticket; // of the write that takes a slot
    std::optional<heavy::Slot> slot;
    std::optional<SessionLock> taken; // of a window whose session is gone

    struct Write {
        std::string name;
        // What it did wrong, or nothing.
        std::function<std::optional<Error>(Db&)> run;
        std::function<void(Db&)> before = [](Db&) {};
    };

    const auto error = [](const auto& result) {
        return result ? std::nullopt : std::optional(result.error());
    };
    const std::vector<Write> writes{
        {"create",
         [&](Db& db) { return error(sessions::create(db, {.cwd = "/new"}, now, locks)); }},
        {"create, past the lock of a window that stayed",
         [&](Db& db) { return error(sessions::create(db, {.cwd = "/new"}, now, locks)); },
         [&](Db& db) {
             const auto last = db.raw().execAndGet("SELECT MAX(id) + 1 FROM sessions").getInt64();
             taken.emplace(SessionLock::acquire(locks, last).value());
         }},
        {"secret", [&](Db& db) { return error(sessions::secret(db, at.lead)); }},
        {"set_place", [&](Db& db) { return error(sessions::set_place(db, at.lead, "/r/b", "b")); }},
        {"set_model", [&](Db& db) { return error(sessions::set_model(db, at.lead, "m2", "[2]")); }},
        {"set_title", [&](Db& db) { return error(sessions::set_title(db, at.lead, "t")); }},
        {"set_status", [&](Db& db) { return error(sessions::set_status(db, at.lead, "s")); }},
        {"set_run", [&](Db& db) { return error(sessions::set_run(db, at.lead, "{}")); }},
        {"prune", [&](Db& db) { return error(sessions::prune(db, "/old", now, 0)); }},
        {"remove", [&](Db& db) { return error(sessions::remove(db, at.lead)); }},
        {"remove_if_unused",
         [&](Db& db) {
             std::optional<SessionLock> none;
             return error(sessions::remove_if_unused(db, at.unused, none));
         }},
        {"append",
         [&](Db& db) {
             return error(
                 messages::append(db, at.lead, {.role = "user", .content_json = R"("new")"}, now));
         }},
        {"update",
         [&](Db& db) {
             return error(messages::update(db, at.message, R"("more")", true, {}, now));
         }},
        {"clear", [&](Db& db) { return error(messages::clear(db, at.lead)); }},
        {"usage", [&](Db& db) { return error(usage::record(db, bill_of(at.sub), now)); }},
        {"typed", [&](Db& db) { return error(typed::add(db, at.lead, "/r", R"("line")")); }},
        {"kv set", [&](Db& db) { return error(kv::set(db, "key", "new")); }},
        {"kv erase", [&](Db& db) { return error(kv::erase(db, "key")); }},
        {"kv replace_if", [&](Db& db) { return error(kv::replace_if(db, "key", "old", "new")); }},
        {"heavy enqueue",
         [&](Db& db) {
             auto queued = heavy::Ticket::enqueue(db, {.repo = "/r", .cmd = "make"}, 1, now);
             if (!queued) {
                 return error(queued);
             }
             ticket.emplace(std::move(*queued));
             return std::optional<Error>{};
         }},
        {"heavy try_take",
         [&](Db&) {
             auto got = ticket->try_take(now);
             if (got && *got) {
                 slot.emplace(std::move(**got)); // held: letting go of it is a write of its own
             }
             return error(got);
         },
         [&](Db& db) {
             ticket.emplace(
                 heavy::Ticket::enqueue(db, {.repo = "/r", .cmd = "make"}, 1, now).value());
         }},
        {"heavy sweep", [&](Db& db) { return error(heavy::sweep(db)); }},
        {"procs record",
         [&](Db& db) { return error(procs::record(db, self(), 7, self(), "make", now)); }},
        {"procs orphans", [&](Db& db) { return error(procs::orphans(db, now)); }},
    };
    std::filesystem::create_directories(locks);
    {
        auto db = Db::open(dir / "seed.db").value();
        at = seed(db, now);
        REQUIRE(db.exec("PRAGMA wal_checkpoint(TRUNCATE)"));
    }
    for (const auto& write : writes) {
        INFO(write.name);
        const TempDir home;
        std::filesystem::copy_file(dir / "seed.db", home / "lol.db");
        auto db = Db::open(home / "lol.db", std::chrono::milliseconds{1}).value();
        write.before(db);
        const auto was = all_of(db);
        {
            SQLite::Database other(home / "lol.db", SQLite::OPEN_READWRITE);
            other.exec("BEGIN IMMEDIATE");
            const auto said = write.run(db);
            CHECK((said && said->code == Code::busy));
            CHECK(all_of(db) == was);
        }
        Fault fault(db);
        fault.at_commit();
        CHECK(write.run(db).has_value());
        CHECK(fault.came());
        CHECK(all_of(db) == was);
        // At its first row, its second, ..., until it gets through them all.
        for (int row = 0;; ++row) {
            INFO("at row " << row);
            fault.at_row(row);
            const auto said = write.run(db);
            REQUIRE(said.has_value() == fault.came());
            CHECK((all_of(db) == was) == fault.came());
            if (!fault.came()) {
                CHECK(row > 0); // it changes at least one
                break;
            }
        }
        slot.reset();
        ticket.reset();
        taken.reset();
    }
}
