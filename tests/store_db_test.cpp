#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sql.hpp"

#include "support/process_state.hpp"
#include "support/store_fakes.hpp"
#include <spawn.h>
#include <sqlite3.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

extern char**
    environ; // NOLINT(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables)

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::TempDir;

TEST_CASE("a small value is read without the big ones beside it", "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    {
        auto db = Db::open(path).value();
        for (const auto* big : {"a", "c", "e"}) { // as the kept model catalogs are
            REQUIRE(kv::set(db, big, std::string(2'000'000, 'x')).has_value());
        }
        REQUIRE(kv::set(db, "d", "small").has_value());
    }
    auto db = Db::open(path).value();
    db.raw().exec("PRAGMA mmap_size = 0"); // a page read from the map is not counted
    const auto pages_read = [&db] {
        int now = 0;
        int peak = 0;
        REQUIRE(sqlite3_db_status(
                    db.raw().getHandle(), SQLITE_DBSTATUS_CACHE_MISS, &now, &peak, 0) == SQLITE_OK);
        return now;
    };
    const int before = pages_read();
    REQUIRE(kv::get(db, "d").value() == "small");
    CHECK(pages_read() - before < 20); // a big value is 488 pages
}

TEST_CASE("a DB from a newer lol is refused, not migrated down", "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    {
        SQLite::Database raw(path.string(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        raw.exec("PRAGMA user_version = 999");
    }
    auto db = Db::open(path);
    REQUIRE_FALSE(db);
    CHECK(db.error().code == Code::newer_schema);
    CHECK(db.error().fix == "lol update");
}

TEST_CASE("a lol.db that a newer lol migrated meanwhile is still used, and known as such",
          "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    auto db = Db::open(path);
    REQUIRE(db);
    CHECK(db->opens_again());
    {
        SQLite::Database newer(path.string(), SQLite::OPEN_READWRITE);
        newer.exec(std::format("PRAGMA user_version = {}", schema_version() + 1));
    }
    const auto refused = Db::open(path);
    const auto again = db->opens_again();
    REQUIRE_FALSE(refused);
    REQUIRE_FALSE(again);
    CHECK(again.error().code == Code::newer_schema);
    CHECK(again.error().message == refused.error().message);
    CHECK(again.error().fix == refused.error().fix);
    CHECK(kv::set(*db, "key", "value"));
    CHECK(kv::get(*db, "key").value() == "value");
}

TEST_CASE("a file that is not a database is reported as damaged with a fix", "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    lol::store::test::write_file(path, std::string(4096, 'x'));
    auto db = Db::open(path);
    REQUIRE_FALSE(db);
    CHECK(db.error().code == Code::corrupt);
    CHECK_FALSE(db.error().fix.empty());
}

TEST_CASE("open_to_read creates nothing and refuses what is no database", "[store]") {
    using namespace std::chrono_literals;
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    CHECK_FALSE(Db::open_to_read(path, 10ms));
    CHECK_FALSE(std::filesystem::exists(path));
    lol::store::test::write_file(path, std::string(4096, 'x'));
    const auto damaged = Db::open_to_read(path, 10ms);
    REQUIRE_FALSE(damaged);
    CHECK(damaged.error().code == Code::corrupt);
}

TEST_CASE("open_to_read reads where nothing can be written, and writes nothing", "[store]") {
    using namespace std::chrono_literals;
    namespace fs = std::filesystem;
    const TempDir dir;
    const auto home = dir.path() / "100% #1?"; // all special in an SQLite URI
    {
        auto db = Db::open(home / "lol.db");
        REQUIRE(db);
        REQUIRE(kv::set(*db, "k", "v"));
    }
    fs::permissions(home, fs::perms::owner_read | fs::perms::owner_exec); // no -shm file either
    {
        auto db = Db::open_to_read(home / "lol.db", 10ms);
        REQUIRE(db);
        CHECK(kv::get(*db, "k").value() == "v");
        CHECK_FALSE(kv::set(*db, "k", "other"));
    }
    fs::permissions(home, fs::perms::owner_all);
}

TEST_CASE("open creates the dir, enables WAL and migrates to the latest version", "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "nested" / ".lol" / "lol.db";
    auto db = Db::open(path);
    REQUIRE(db);
    CHECK(std::filesystem::exists(path));
    CHECK(db->user_version() == schema_version());
    CHECK(db->raw().execAndGet("PRAGMA journal_mode").getString() == "wal");
    CHECK(db->raw().execAndGet("PRAGMA foreign_keys").getInt() == 1);
    CHECK(db->raw().execAndGet("PRAGMA synchronous").getInt() == 1); // NORMAL
}

TEST_CASE("reopening an up-to-date DB keeps its data", "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    {
        auto db = Db::open(path);
        REQUIRE(db);
        REQUIRE(kv::set(*db, "k", "v"));
    }
    auto db = Db::open(path);
    REQUIRE(db);
    CHECK(kv::get(*db, "k").value() == "v");
}

TEST_CASE("closing writes nothing: an exit never waits for another lol", "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    auto other = Db::open(path).value(); // the last one to close tidies the WAL away
    const auto version = [&] { return other.raw().execAndGet("PRAGMA data_version").getInt(); };
    int before = 0;
    {
        auto db = Db::open(path).value();
        REQUIRE(db.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n"
                        " WHERE i < 2000) INSERT INTO sessions (cwd, scope, created_at, updated_at)"
                        " SELECT '/r', '/r', i, i FROM n"));
        // What SQLite plans by an index it would like to have looked at.
        REQUIRE(db.raw().execAndGet("SELECT COUNT(*) FROM sessions WHERE parent_id = 7").getInt() ==
                0);
        before = version();
    }
    CHECK(version() == before);
}

TEST_CASE("a transaction rolls back unless committed", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    {
        auto txn = Txn::begin(*db);
        REQUIRE(txn);
        REQUIRE(kv::set(*db, "dropped", "1"));
    }
    CHECK_FALSE(kv::get(*db, "dropped").value());
    {
        auto txn = Txn::begin(*db);
        REQUIRE(txn);
        REQUIRE(kv::set(*db, "kept", "1"));
        REQUIRE(txn->commit());
        CHECK(txn->commit().error().code == Code::invalid);
    }
    CHECK(kv::get(*db, "kept").value() == "1");
}

TEST_CASE("a nested transaction is a savepoint: its rollback keeps the outer work", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    auto outer = Txn::begin(*db);
    REQUIRE(outer);
    REQUIRE(kv::set(*db, "outer", "1"));
    {
        auto inner = Txn::begin(*db);
        REQUIRE(inner);
        REQUIRE(kv::set(*db, "inner", "1"));
    }
    REQUIRE(outer->commit());
    CHECK(kv::get(*db, "outer").value() == "1");
    CHECK_FALSE(kv::get(*db, "inner").value());
}

TEST_CASE("a SQL error comes back as an Error, never an exception", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db");
    REQUIRE(db);
    auto bad = db->exec("SELECT * FROM no_such_table");
    REQUIRE_FALSE(bad);
    CHECK(bad.error().code == Code::sqlite);
}

TEST_CASE("two processes opening a fresh DB at once both migrate it safely",
          "[store][concurrency]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    auto opener = [&] {
        for (int i = 0; i < 20; ++i) {
            auto db = Db::open(path);
            if (!db || db->user_version() != schema_version()) {
                return 1;
            }
        }
        return 0;
    };
    Child a(opener);
    Child b(opener);
    CHECK(a.wait() == 0);
    CHECK(b.wait() == 0);
}

TEST_CASE("the dir lol.db creates is owner-only: transcripts are private", "[store]") {
    const TempDir dir;
    const auto home = dir.path() / "home" / ".lol";
    REQUIRE(Db::open(home / "lol.db"));
    namespace fs = std::filesystem;
    CHECK(fs::status(home).permissions() == fs::perms::owner_all);
}

TEST_CASE("a home that cannot hold ~/.lol is named, with what to set", "[store]") {
    const TempDir dir;
    const auto home = dir.path() / "home";
    lol::store::test::write_file(home, "a file"); // root writes to any directory, never into this
    const auto db = Db::open(home / ".lol" / "lol.db");
    REQUIRE_FALSE(db);
    CHECK(db.error().code == Code::io);
    CHECK(db.error().message.contains((home / ".lol").string()));
    CHECK(db.error().fix ==
          std::format("HOME must be a directory you can write: export HOME=/path/to/one (now: {})",
                      home.string()));
}

TEST_CASE("a damaged lol.db is named, and the fix moves its WAL with it", "[store]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    // Runs a fix as it is pasted.
    const auto run_fix = [](std::string fix) {
        std::string sh = "/bin/sh";
        std::string c = "-c";
        const std::array<char*, 4> argv{sh.data(), c.data(), fix.data(), nullptr};
        pid_t pid = 0;
        REQUIRE(::posix_spawn(&pid, sh.c_str(), nullptr, nullptr, argv.data(), environ) == 0);
        int status = 0;
        REQUIRE(::waitpid(pid, &status, 0) == pid);
        REQUIRE(WIFEXITED(status));
        CHECK(WEXITSTATUS(status) == 0);
    };
    // Damaged twice: each fix keeps its own copy, the second never overwrites the first.
    for (int round = 1; round <= 2; ++round) {
        INFO("round " << round);
        lol::store::test::write_file(path, std::string(4096, static_cast<char>('0' + round)));
        lol::store::test::write_file(dir.path() / "lol.db-wal", "");
        lol::store::test::write_file(dir.path() / "lol.db-shm", "");
        auto db = Db::open(path);
        REQUIRE_FALSE(db);
        CHECK(db.error().code == Code::corrupt);
        CHECK(db.error().message.contains(path.string()));
        // The fix moves it, not lol: the message must not sound as if it were done.
        CHECK(db.error().message.ends_with(
            "; the line below moves it aside, and lol starts a fresh one"));
        // All three files go: the database alone, moved, would meet its old WAL again.
        run_fix(db.error().fix);
        for (const auto* name : {"lol.db", "lol.db-wal", "lol.db-shm"}) {
            INFO(name);
            CHECK_FALSE(std::filesystem::exists(dir.path() / name));
        }
    }
    std::vector<std::string> kept;
    for (const auto& entry : std::filesystem::directory_iterator(dir.path())) {
        if (entry.path().filename().string().starts_with("broken-lol.db")) {
            kept.push_back(lol::store::test::read_file(entry.path() / "lol.db").substr(0, 1));
            CHECK(std::filesystem::exists(entry.path() / "lol.db-wal"));
        }
    }
    std::ranges::sort(kept);
    CHECK(kept == std::vector<std::string>{"1", "2"});
    CHECK(Db::open(path));
}

TEST_CASE("a lol.db that cannot be written is named, with a fix", "[store]") {
    if (::geteuid() == 0) {
        SKIP("root writes to any file");
    }
    namespace fs = std::filesystem;
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    {
        lol::store::test::write_file(path, ""); // no schema yet, so open() has to write
    }
    fs::permissions(path, fs::perms::owner_read);
    const auto db = Db::open(path);
    REQUIRE_FALSE(db);
    INFO(db.error().message);
    CHECK(db.error().message.contains(path.string()));
    CHECK(db.error().message.contains("cannot be written"));
    CHECK(db.error().fix.contains("chown"));
}

TEST_CASE("the reason that a lol.db cannot be opened is the system's own", "[store]") {
    // Failure first: a full disk was "disk I/O error" and everything else "unable to open database
    // file", without a word on what to do.
    const TempDir dir;
    const auto path = dir.path() / "home" / ".lol" / "lol.db";
    {
        const lol::test::ScopedSignal no_sigxfsz(SIGXFSZ, SIG_IGN);
        const lol::test::ScopedRlimit files(RLIMIT_FSIZE, 0);
        REQUIRE(files.ok());
        const auto db = Db::open(path);
        REQUIRE_FALSE(db);
        CHECK(db.error().message ==
              std::format("{} cannot be written: File too large", path.string()));
    }
    // No probe is left behind.
    for (const auto& entry : std::filesystem::directory_iterator(path.parent_path())) {
        CHECK_FALSE(entry.path().string().contains("probe"));
    }
    {
        const auto first_free = ::dup(0);
        REQUIRE(first_free > 0);
        ::close(first_free);
        const lol::test::ScopedRlimit files(RLIMIT_NOFILE, static_cast<rlim_t>(first_free));
        REQUIRE(files.ok());
        const auto db = Db::open(path);
        REQUIRE_FALSE(db);
        CHECK(db.error().message.ends_with("Too many open files"));
        CHECK(db.error().fix.contains("ulimit -n"));
    }
    REQUIRE(Db::open(path).has_value());
    if (::geteuid() != 0) { // root opens any file
        std::filesystem::remove(path);
        std::filesystem::permissions(path.parent_path(), std::filesystem::perms::owner_exec);
        const auto db = Db::open(path);
        std::filesystem::permissions(path.parent_path(), std::filesystem::perms::owner_all);
        REQUIRE_FALSE(db);
        CHECK(db.error().message.ends_with("Permission denied"));
        CHECK(db.error().fix.contains("chown"));
    }

    const auto full = detail::cannot_open(path, {.error = ENOSPC});
    CHECK(full.code == Code::full);
    CHECK(full.fix.contains("df -h"));
    CHECK(detail::cannot_open(path, {.error = EROFS}).fix.contains("export HOME="));
    // Else it was "another lol is writing to it".
    const auto no_locks = detail::cannot_open(path, {.error = ENOLCK, .locks = true});
    CHECK(no_locks.code == Code::io);
    CHECK(no_locks.message.contains("has no file locks"));
    CHECK(no_locks.fix.contains("local disk"));
}

TEST_CASE("a lol.db that stays busy is named, and says to wait", "[store][concurrency]") {
    // Proves: a lock held past the busy wait is waited for that long, then a busy error that names
    // the file and says what to do. The wait is an option of open(): 100 ms here, not 5 s.
    constexpr std::chrono::milliseconds kWait{100};
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    REQUIRE(Db::open(path));
    // Another process holds an exclusive lock past the busy wait: even reading the version waits.
    SQLite::Database holder(path.string(), SQLite::OPEN_READWRITE);
    holder.exec("PRAGMA locking_mode = EXCLUSIVE; BEGIN EXCLUSIVE");
    holder.exec("CREATE TABLE hold (x)"); // takes the lock now
    const auto started = std::chrono::steady_clock::now();
    auto db = Db::open(path, kWait);
    CHECK(std::chrono::steady_clock::now() - started >= kWait); // not refused at once
    REQUIRE_FALSE(db);
    CHECK(db.error().code == Code::busy);
    CHECK(db.error().message.contains(path.string()));
    CHECK_FALSE(db.error().fix.empty());
}

TEST_CASE("a second lol opens lol.db while another holds the write lock", "[store][concurrency]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    REQUIRE(Db::open(path));
    // A long write (a VACUUM of a big lol.db takes seconds): readers go on, a migration would wait.
    SQLite::Database writer(path.string(), SQLite::OPEN_READWRITE);
    writer.exec("BEGIN IMMEDIATE");
    writer.exec("INSERT INTO kv (key, value) VALUES ('w', 'x')");
    const auto started = std::chrono::steady_clock::now();
    auto db = Db::open(path);
    REQUIRE(db.has_value());
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(2));
    CHECK(db->user_version().value() == schema_version());
    writer.exec("ROLLBACK");
}
