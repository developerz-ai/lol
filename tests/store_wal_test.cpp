// What lol.db waits for the disk for (docs/idea/16-systems-tricks.md § SQLite): the first save of a
// start syncs nothing, everything a power cut could damage is synced as before, a kill -9 loses
// nothing that was saved, and a full disk is said to be one.
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"

#include "support/store_fakes.hpp"
#include <sqlite3.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <string>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::TempDir;

namespace {

// SQLite's default VFS with every xSync of the database and its WAL counted. Its callbacks carry no
// context, so the counts live in one place; a SyncWatch owns them for a test. Each of the two has a
// method table of its own, and journals keep theirs: SQLite locks through one and not the other.
struct Counting {
    sqlite3_vfs vfs{};
    sqlite3_io_methods wal{};
    sqlite3_io_methods db{};
    int (*sync)(sqlite3_file*, int) = nullptr;
    int wal_syncs = 0;
    int db_syncs = 0;
    bool full = false; // the disk: no write goes through
};

Counting& counting() {
    static Counting state;
    return state;
}

int open_counted(sqlite3_vfs* vfs, const char* name, sqlite3_file* file, int flags, int* out) {
    auto* real = static_cast<sqlite3_vfs*>(vfs->pAppData);
    const int rc = real->xOpen(real, name, file, flags, out);
    if (rc != SQLITE_OK || (flags & (SQLITE_OPEN_MAIN_DB | SQLITE_OPEN_WAL)) == 0) {
        return rc;
    }
    auto& state = counting();
    const bool is_wal = (flags & SQLITE_OPEN_WAL) != 0;
    auto& methods = is_wal ? state.wal : state.db;
    methods = *file->pMethods;
    state.sync = methods.xSync;
    methods.xSync = is_wal ? [](sqlite3_file* f, int how) {
        ++counting().wal_syncs;
        return counting().sync(f, how);
    } : [](sqlite3_file* f, int how) {
        ++counting().db_syncs;
        return counting().sync(f, how);
    };
    if (state.full) {
        methods.xWrite = [](sqlite3_file*, const void*, int, sqlite3_int64) { return SQLITE_FULL; };
    }
    file->pMethods = &methods;
    return rc;
}

class SyncWatch {
public:
    explicit SyncWatch(bool full_disk = false) {
        auto& state = counting();
        auto* real = sqlite3_vfs_find(nullptr);
        state = {};
        state.vfs = *real;
        state.vfs.pNext = nullptr;
        state.vfs.zName = "counting";
        state.vfs.pAppData = real;
        state.vfs.xOpen = open_counted;
        state.full = full_disk;
        REQUIRE(sqlite3_vfs_register(&state.vfs, 1) == SQLITE_OK);
    }

    SyncWatch(const SyncWatch&) = delete;
    SyncWatch& operator=(const SyncWatch&) = delete;
    SyncWatch(SyncWatch&&) = delete;
    SyncWatch& operator=(SyncWatch&&) = delete;

    ~SyncWatch() { sqlite3_vfs_unregister(&counting().vfs); }

    [[nodiscard]] static int wal() { return counting().wal_syncs; }

    [[nodiscard]] static int db() { return counting().db_syncs; }
};

// A lol.db an earlier lol left: up to date, closed, its WAL gone.
std::filesystem::path left_by_an_earlier_lol(const TempDir& dir) {
    auto path = dir.path() / "lol.db";
    REQUIRE(Db::open(path));
    REQUIRE_FALSE(std::filesystem::exists(path.string() + "-wal"));
    return path;
}

Result<Created> new_session(Db& db) {
    return sessions::create(db, {.cwd = "/w", .repo_root = "/w"}, std::chrono::system_clock::now());
}

int synchronous(Db& db) {
    return db.raw().execAndGet("PRAGMA synchronous").getInt();
}

constexpr int kNormal = 1;

} // namespace

TEST_CASE("a start saves its session without waiting for the disk", "[store]") {
    const TempDir dir;
    const auto path = left_by_an_earlier_lol(dir);
    const SyncWatch syncs;
    auto db = Db::open(path).value();
    REQUIRE(new_session(db));
    CHECK(syncs.wal() == 0);
    CHECK(syncs.db() == 0);

    // Only that one save: a checkpoint still syncs the WAL and then the database.
    CHECK(synchronous(db) == kNormal);
    REQUIRE(db.exec("PRAGMA wal_checkpoint(PASSIVE)"));
    CHECK(syncs.wal() > 0);
    CHECK(syncs.db() > 0);
}

TEST_CASE("a WAL another lol has written keeps the sync of its header", "[store]") {
    const TempDir dir;
    const auto path = left_by_an_earlier_lol(dir);
    const SyncWatch syncs;
    auto db = Db::open(path).value(); // finds no WAL
    auto other = Db::open(path).value();
    REQUIRE(kv::set(other, "k", "v"));
    REQUIRE(other.exec("PRAGMA wal_checkpoint(PASSIVE)"));
    // The next save starts that WAL again, over its old frames: without the sync a power cut could
    // leave the old header before new frames, and SQLite would replay stale pages.
    const int before = syncs.wal();
    REQUIRE(new_session(db));
    CHECK(syncs.wal() > before);
    CHECK(synchronous(db) == kNormal);
}

TEST_CASE("a first save big enough for a checkpoint leaves it to a save that syncs", "[store]") {
    const TempDir dir;
    const auto path = left_by_an_earlier_lol(dir);
    const auto size = std::filesystem::file_size(path);
    const SyncWatch syncs;
    auto db = Db::open(path).value();
    {
        auto txn = Txn::begin(db).value();
        REQUIRE(kv::set(db, "big", std::string(8'000'000, 'x'))); // SQLite checkpoints at 4 MB
        REQUIRE(txn.commit());
    }
    CHECK(syncs.wal() == 0);
    CHECK(std::filesystem::file_size(path) == size); // nothing went into lol.db unsynced
    REQUIRE(kv::set(db, "small", "x"));
    CHECK(syncs.wal() > 0);
    CHECK(syncs.db() > 0);
    CHECK(std::filesystem::file_size(path) > size);
}

TEST_CASE("a first save that is rolled back leaves the next one as safe", "[store]") {
    const TempDir dir;
    const auto path = left_by_an_earlier_lol(dir);
    const SyncWatch syncs;
    auto db = Db::open(path).value();
    {
        auto txn = Txn::begin(db).value();
        REQUIRE(kv::set(db, "gone", "x"));
    }
    CHECK(synchronous(db) == kNormal);
    REQUIRE(new_session(db));
    CHECK(syncs.wal() == 0);
    CHECK(synchronous(db) == kNormal);
    CHECK_FALSE(kv::get(db, "gone").value().has_value());
}

TEST_CASE("a kill -9 right after the first save loses nothing of it", "[store]") {
    const TempDir dir;
    const auto path = left_by_an_earlier_lol(dir);
    Child lol([&path] {
        auto db = Db::open(path);
        if (!db || !new_session(*db) || !kv::set(*db, "k", "v")) {
            return 1;
        }
        ::raise(SIGKILL); // no destructor, no checkpoint
        return 2;
    });
    REQUIRE(lol.wait() == 128 + SIGKILL);
    auto db = Db::open(path).value();
    CHECK(sessions::get(db, 1).value().cwd == "/w");
    CHECK(kv::get(db, "k").value() == "v");
    CHECK(db.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
}

TEST_CASE("a full disk is said to be one, with where to look", "[store]") {
    const TempDir dir;
    {
        const SyncWatch full(true);
        const auto db = Db::open(dir.path() / "lol.db");
        REQUIRE_FALSE(db);
        CHECK(db.error().code == Code::full);
        CHECK(db.error().message.contains((dir.path() / "lol.db").string()));
        CHECK(db.error().fix ==
              std::format("free some space there: df -h '{}'", dir.path().string()));
    }
    // In the middle of a run too, where only ~/.lol is known.
    auto again = Db::open(dir.path() / "lol.db");
    INFO((again ? std::string{} : again.error().message));
    REQUIRE(again);
    auto& db = *again;
    const int pages = db.raw().execAndGet("PRAGMA page_count").getInt();
    db.raw().exec(std::format("PRAGMA max_page_count = {}", pages));
    const auto saved = kv::set(db, "big", std::string(100'000, 'x'));
    REQUIRE_FALSE(saved);
    CHECK(saved.error().code == Code::full);
    CHECK(saved.error().fix == "free some space there: df -h ~/.lol");
}
