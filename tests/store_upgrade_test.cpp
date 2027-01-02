// lol.db as earlier releases wrote it, opened by this lol: the schema only moves forward, and
// nothing a user had is lost (decision 014, the v1 promise). The fixtures are SQL dumps of a
// lol.db built from each tag's own migrations (tests/fixtures/db/); a release that changes the
// schema adds its own fixture here.
#include "lol/app/unfinished.hpp"
#include "lol/provider/message.hpp"
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/typed.hpp"
#include "lol/store/usage.hpp"

#include "support/store_fakes.hpp"
#include <fcntl.h>
#include <signal.h> // NOLINT(modernize-deprecated-headers): kill(2)
#include <sqlite3.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <format>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::FakeClock;
using lol::store::test::read_file;
using lol::store::test::TempDir;

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kRepo = "/work/calc";

// The fixture's lol.db, as that release left it on disk.
fs::path restore(const TempDir& dir, std::string_view release) {
    const auto sql = read_file(fs::path(LOL_SOURCE_DIR) / "tests" / "fixtures" / "db" /
                               std::format("lol-{}.sql", release));
    REQUIRE_FALSE(sql.empty());
    const auto path = dir.path() / ".lol" / "lol.db";
    fs::create_directories(path.parent_path());
    SQLite::Database db(path.string(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db.exec(sql);
    db.exec("PRAGMA journal_mode = WAL");
    return path;
}

int count(Db& db, std::string_view table) {
    return db.raw().execAndGet(std::format("SELECT COUNT(*) FROM {}", table)).getInt();
}

// Every table's and index's SQL: a DB migrated up to HEAD must look like a fresh one. Without
// SQLite's own: the statistics an older lol took.
std::vector<std::string> schema_of(Db& db) {
    std::vector<std::string> out;
    SQLite::Statement q(db.raw(),
                        "SELECT name || ': ' || sql FROM sqlite_master WHERE sql IS NOT NULL"
                        " AND name NOT LIKE 'sqlite_%' ORDER BY name");
    while (q.executeStep()) {
        out.push_back(q.getColumn(0).getString());
    }
    return out;
}

bool session_secret_empty(Db& db, std::int64_t id) {
    SQLite::Statement q(db.raw(), "SELECT secret = '' FROM sessions WHERE id = ?");
    q.bind(1, id);
    return q.executeStep() && q.getColumn(0).getInt() == 1;
}

// For a forked child, on every connection it opens from here on.

std::string kill_before; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): a C hook's

// kill -9 as the first statement that starts with `kill_before` begins.
int watch_statements(sqlite3* db, const char** /*error*/, const void* /*api*/) {
    return sqlite3_trace_v2(
        db,
        SQLITE_TRACE_STMT,
        [](unsigned /*event*/, void* /*context*/, void* /*statement*/, void* sql) {
            if (std::string_view{static_cast<const char*>(sql)}.starts_with(kill_before)) {
                ::kill(::getpid(), SIGKILL);
            }
            return 0;
        },
        nullptr);
}

// The database may not take one page more, as on a full disk.
int no_room_to_grow(sqlite3* db, const char** /*error*/, const void* /*api*/) {
    return sqlite3_exec(db, "PRAGMA max_page_count = 1", nullptr, nullptr, nullptr);
}

} // namespace

TEST_CASE("upgrade: a newer lol.db than this lol is refused, not changed", "[store][upgrade]") {
    const TempDir dir;
    const auto path = restore(dir, "v0.1.3");
    {
        SQLite::Database raw(path.string(), SQLite::OPEN_READWRITE);
        raw.exec(std::format("PRAGMA user_version = {}", schema_version() + 1));
    }
    const auto db = Db::open(path);
    REQUIRE_FALSE(db.has_value());
    CHECK(db.error().code == Code::newer_schema);
    CHECK(db.error().fix == "lol update");
}

TEST_CASE("upgrade: lol.db of an earlier release opens, migrated, with nothing lost",
          "[store][upgrade]") {
    const auto release =
        GENERATE(as<std::string>{}, "v0.1.0", "v0.1.3", "v1.0.0", "v1.1.0", "v1.10.0");
    // v1.0.0 carried v0.1.3's rows up and archived one message in a compaction; v1.1.0 carried
    // those up and gave the session a secret; v1.10.0 carried them on.
    const int archived_before = release >= "v1.0.0" ? 1 : 0;
    INFO(release);
    const TempDir dir;
    const auto path = restore(dir, release);

    auto db = Db::open(path);
    REQUIRE(db.has_value());
    CHECK(db->user_version().value() == schema_version());

    // The migrated schema is the one a fresh lol.db gets: every migration only appends.
    const TempDir fresh_dir;
    auto fresh = Db::open(fresh_dir.path() / "lol.db").value();
    CHECK(schema_of(*db) == schema_of(fresh));

    // Every row is still there.
    CHECK(count(*db, "sessions") == 3);
    CHECK(count(*db, "messages") == 7);
    CHECK(count(*db, "usage") == 3);
    CHECK(count(*db, "usage_daily") == 1);
    CHECK(count(*db, "catalog") == 2);
    CHECK(count(*db, "kv") == 3);
    CHECK(count(*db, "messages_archive") == archived_before);
    CHECK(count(*db, "typed") == 0); // what an older lol was told is not known apart
    CHECK(kv::get(*db, "autocompact").value() == "80%");
    CHECK(kv::get(*db, "default_model").value() == "work/claude-x");
    const auto spent = db->raw().execAndGet("SELECT SUM(cost_usd) FROM usage").getDouble();
    CHECK(spent > 0.0122);
    CHECK(spent < 0.0124);

    // `lol -c` here: the unfinished run is offered, its run and transcript read back.
    const auto latest = sessions::latest(*db, scope_of(kRepo, kRepo), 1).value();
    REQUIRE(latest.size() == 1);
    const auto& session = latest.front();
    CHECK(session.id == 1);
    CHECK(session.status == "stopped: lol was closed");
    CHECK(session.cost_usd.value_or(0) > 0.012);
    const auto work = lol::app::work_state_from(session.run_json);
    const auto* run = work.run ? &*work.run : nullptr;
    REQUIRE(run != nullptr);
    CHECK(run->goal == "make the adder add");
    CHECK(run->done_when == std::vector<std::string>{"./test.sh exits 0"});
    CHECK(run->judged);
    REQUIRE(work.todo.size() == 1);
    CHECK(work.todo[0].text == "fix calc.sh");
    const auto stored = messages::list(*db, session.id).value();
    REQUIRE(stored.size() == 4);
    for (const auto& m : stored) {
        INFO(m.content_json);
        const auto parsed = lol::provider::parse_message(m.content_json);
        REQUIRE(parsed.has_value());
        CHECK(lol::provider::to_string(parsed->role) == m.role);
    }
    CHECK(sessions::children(*db, session.id).value().size() == 1);

    // The resumed session goes on: a message, a compaction's rewrite (the new archive), retention.
    FakeClock clock;
    REQUIRE(messages::append(*db, session.id, {.role = "user", .content_json = "{}"}, clock.at()));
    REQUIRE(messages::clear(*db, session.id));
    CHECK(messages::archived(*db, session.id).value().size() ==
          5 + static_cast<std::size_t>(archived_before));
    // RT1: a session of an older lol gets its secret when it is resumed, and keeps it.
    const bool had_secret = release.starts_with("v1.1");
    CHECK(session_secret_empty(*db, session.id) != had_secret);
    const auto secret = sessions::secret(*db, session.id).value();
    CHECK(secret.size() == 32);
    CHECK((secret == "00112233445566778899aabbccddeeff") == had_secret);
    CHECK(sessions::secret(*db, session.id).value() == secret);
    REQUIRE(sessions::create(
        *db, {.cwd = std::string{kRepo}, .repo_root = std::string{kRepo}}, clock.at()));
    CHECK(sessions::get(*db, session.id));

    // Opening again is a no-op.
    {
        const Db closing = std::move(*db);
    }
    auto again = Db::open(path);
    REQUIRE(again.has_value());
    CHECK(again->user_version().value() == schema_version());
    CHECK(count(*again, "sessions") == 4);
}

TEST_CASE("upgrade: lol.db of an earlier release learns to shrink in steps, with nothing lost",
          "[store][upgrade]") {
    const auto release =
        GENERATE(as<std::string>{}, "v0.1.0", "v0.1.3", "v1.0.0", "v1.1.0", "v1.10.0");
    INFO(release);
    const TempDir dir;
    const auto paths = lol::store::test::paths_of(dir);
    const auto path = restore(dir, release);
    auto db = Db::open(path).value();
    const auto schema = schema_of(db);
    const auto rows = [&db] {
        std::vector<int> out;
        for (const auto* table : {"sessions", "messages", "messages_archive", "usage", "kv"}) {
            out.push_back(count(db, table));
        }
        return out;
    };
    const auto before = rows();
    Maintenance any_size{db, paths, FakeClock{}.now(), 0};
    for (const auto* did : {"checkpointed, vacuumed", "checkpointed, gave back 1 MB"}) {
        REQUIRE(db.exec("CREATE TABLE junk (b BLOB); INSERT INTO junk VALUES (zeroblob(2000000));"
                        "DROP TABLE junk"));
        CHECK(any_size.database().value() == did);
        CHECK(db.raw().execAndGet("PRAGMA auto_vacuum").getInt() == 2);
        CHECK(db.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
        CHECK(schema_of(db) == schema);
        CHECK(rows() == before);
    }
}

TEST_CASE("upgrade: a lol killed in the middle of the migration loses nothing",
          "[store][upgrade]") {
    struct Kill {
        std::string at;
        std::string release;
        int version; // of its lol.db
    };

    // Each step of v6 and of v7, and what makes it final.
    const auto [killed_at, release, version] =
        GENERATE(Kill{"INSERT INTO kv_by_rowid", "v1.1.0", 5},
                 Kill{"DROP TABLE kv", "v1.1.0", 5},
                 Kill{"ALTER TABLE kv_by_rowid", "v1.1.0", 5},
                 Kill{"PRAGMA user_version = 6", "v1.1.0", 5},
                 Kill{"COMMIT", "v1.1.0", 5},
                 Kill{"CREATE INDEX typed_by_repo", "v1.10.0", 6},
                 Kill{"CREATE INDEX typed_by_session", "v1.10.0", 6},
                 Kill{"PRAGMA user_version = 7", "v1.10.0", 6},
                 Kill{"COMMIT", "v1.10.0", 6});
    INFO(release << " at " << killed_at);
    const TempDir dir;
    const auto path = restore(dir, release);
    Child upgrade([&] {
        kill_before = killed_at;
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(&watch_statements)); // NOLINT
        return Db::open(path) ? 0 : 1;
    });
    REQUIRE(upgrade.wait() == 128 + SIGKILL);

    {
        SQLite::Database raw(path.string(), SQLite::OPEN_READWRITE);
        CHECK(raw.execAndGet("PRAGMA user_version").getInt() == version);
    }
    auto db = Db::open(path);
    REQUIRE(db.has_value());
    CHECK(db->user_version().value() == schema_version());
    CHECK(count(*db, "kv") == 3);
    CHECK(count(*db, "sessions") == 3);
    CHECK(count(*db, "messages") == 7);
    CHECK(kv::get(*db, "default_model").value() == "work/claude-x");
    CHECK(db->raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
}

TEST_CASE("upgrade: many lols upgrade one lol.db at once, some killed, beside an older one at work",
          "[store][upgrade][concurrency]") {
    const auto release =
        GENERATE(as<std::string>{}, "v0.1.0", "v0.1.3", "v1.0.0", "v1.1.0", "v1.10.0");
    constexpr unsigned kSeed = 20261223;
    INFO(release << ", seed " << kSeed);
    std::mt19937 rng(kSeed);
    constexpr int kRounds = 3;
    constexpr int kLols = 6;
    for (int round = 0; round < kRounds; ++round) {
        const TempDir dir;
        const auto path = restore(dir, release);
        // The older lol: it opened lol.db before, keeps its prepared statements, and goes on
        // reading and saving with the columns it knows. Its exit code is how often it saved.
        std::array<int, 2> stop{};
        REQUIRE(::pipe(stop.data()) == 0);
        Child older([&] {
            ::close(stop[1]);
            ::fcntl(stop[0], F_SETFL, O_NONBLOCK);
            try {
                SQLite::Database db(path.string(), SQLite::OPEN_READWRITE, 10'000);
                SQLite::Statement get(db, "SELECT value FROM kv WHERE key = 'default_model'");
                SQLite::Statement say(db,
                                      "INSERT INTO messages (session_id, seq, role, content_json,"
                                      " created_at) VALUES (1, ?, 'user', '\"older\"', 0)");
                int saved = 0;
                char ended = 0;
                while (saved < 100 && ::read(stop[0], &ended, 1) < 0) {
                    if (!get.executeStep() || get.getColumn(0).getString() != "work/claude-x") {
                        return 201;
                    }
                    get.reset();
                    say.bind(1, 1000 + saved);
                    say.exec();
                    say.reset();
                    ++saved;
                    ::usleep(1000);
                }
                return saved;
            } catch (const std::exception&) {
                return 200;
            }
        });
        ::close(stop[0]);
        std::vector<std::unique_ptr<Child>> lols;
        for (int i = 0; i < kLols; ++i) {
            lols.push_back(std::make_unique<Child>([&path, i] {
                auto db = Db::open(path);
                return db && kv::set(*db, std::format("lol:{}", i), "here") ? 0 : 1;
            }));
        }
        ::usleep(static_cast<useconds_t>(rng() % 20'000));
        lols[0]->kill(SIGKILL);
        ::usleep(static_cast<useconds_t>(rng() % 5'000));
        lols[1]->kill(SIGKILL);
        for (int i = 2; i < kLols; ++i) {
            CHECK(lols[static_cast<std::size_t>(i)]->wait() == 0);
        }
        lols.clear();
        ::close(stop[1]);
        const int saved = older.wait();
        CHECK(saved <= 100);

        auto db = Db::open(path);
        REQUIRE(db.has_value());
        const TempDir fresh_dir;
        auto fresh = Db::open(fresh_dir.path() / "lol.db").value();
        CHECK(schema_of(*db) == schema_of(fresh));
        CHECK(count(*db, "messages") == 7 + saved);
        CHECK(count(*db, "sessions") == 3);
        CHECK(kv::get(*db, "default_model").value() == "work/claude-x");
        for (int i = 2; i < kLols; ++i) {
            CHECK(kv::get(*db, std::format("lol:{}", i)).value() == "here");
        }
        CHECK(db->raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
    }
}

TEST_CASE("upgrade: a disk without room for the faster kv keeps the one it has",
          "[store][upgrade]") {
    const TempDir dir;
    const auto path = restore(dir, "v1.1.0");
    Child upgrade([&] {
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(&no_room_to_grow)); // NOLINT
        auto db = Db::open(path);
        const bool usable = db && db->user_version().value() == 5 &&
                            kv::get(*db, "default_model").value() == "work/claude-x" &&
                            kv::set(*db, "autocompact", "70%") &&
                            sessions::set_title(*db, 1, "goes on") &&
                            messages::list(*db, 1).value().size() == 4;
        return usable ? 0 : 1;
    });
    CHECK(upgrade.wait() == 0);
    auto db = Db::open(path); // there is room again
    REQUIRE(db.has_value());
    CHECK(db->user_version().value() == schema_version());
    CHECK(count(*db, "kv") == 3);
    CHECK(kv::get(*db, "autocompact").value() == "70%");
}

TEST_CASE("upgrade: a disk without room for the typed lines keeps all else at work",
          "[store][upgrade]") {
    const TempDir dir;
    const auto path = restore(dir, "v1.10.0");
    Child upgrade([&] {
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(&no_room_to_grow)); // NOLINT
        auto db = Db::open(path);
        if (!db || db->user_version().value() != 6 || typed::lines(*db, kRepo)) {
            return 1;
        }
        // A line that finds no table costs the transaction it is in nothing.
        auto txn = Txn::begin(*db);
        const bool kept = txn && sessions::set_title(*db, 1, "goes on") &&
                          !typed::add(*db, 1, kRepo, "[]") && txn->commit();
        return kept && sessions::get(*db, 1).value().title == "goes on" ? 0 : 1;
    });
    CHECK(upgrade.wait() == 0);
    auto db = Db::open(path); // there is room again
    REQUIRE(db.has_value());
    CHECK(db->user_version().value() == schema_version());
    CHECK(sessions::get(*db, 1).value().title == "goes on");
    CHECK(typed::add(*db, 1, kRepo, "[]"));
}

TEST_CASE("upgrade: a schema the code needs is still an error on a full disk", "[store][upgrade]") {
    const TempDir dir;
    const auto path = restore(dir, "v0.1.0");
    Child upgrade([&] {
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(&no_room_to_grow)); // NOLINT
        const auto db = Db::open(path);
        return !db && db.error().message.contains("full") ? 0 : 1;
    });
    CHECK(upgrade.wait() == 0);
}

TEST_CASE("upgrade: heavy rows of an earlier release count as the heavy pool", "[store][upgrade]") {
    const TempDir dir;
    const auto path = restore(dir, "v0.1.3");
    {
        SQLite::Database raw(path.string(), SQLite::OPEN_READWRITE);
        raw.exec("INSERT INTO heavy_queue (pid, pid_start, host, repo, cmd, requested_at)"
                 " VALUES (1, 1, 'h', '/r', 'make', 0)");
    }
    auto db = Db::open(path).value();
    CHECK(db.raw().execAndGet("SELECT pool FROM heavy_queue").getString() == "heavy");
}
