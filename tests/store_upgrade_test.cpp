// lol.db as earlier releases wrote it, opened by this lol: the schema only moves forward, and
// nothing a user had is lost (decision 014, the v1 promise). The fixtures are SQL dumps of a
// lol.db built from each tag's own migrations (tests/fixtures/db/); a release that changes the
// schema adds its own fixture here.
#include "lol/app/unfinished.hpp"
#include "lol/provider/message.hpp"
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/usage.hpp"

#include "support/store_fakes.hpp"

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace lol::store;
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

// Every table's and index's SQL: a DB migrated up to HEAD must look like a fresh one.
std::map<std::string, std::string> schema_of(Db& db) {
    std::map<std::string, std::string> out;
    SQLite::Statement q(db.raw(),
                        "SELECT name, sql FROM sqlite_master WHERE sql IS NOT NULL ORDER BY name");
    while (q.executeStep()) {
        out.emplace(q.getColumn(0).getString(), q.getColumn(1).getString());
    }
    return out;
}

bool session_secret_empty(Db& db, std::int64_t id) {
    SQLite::Statement q(db.raw(), "SELECT secret = '' FROM sessions WHERE id = ?");
    q.bind(1, id);
    return q.executeStep() && q.getColumn(0).getInt() == 1;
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
    const auto release = GENERATE(as<std::string>{}, "v0.1.0", "v0.1.3", "v1.0.0");
    // v1.0.0 carried v0.1.3's rows up and archived one message in a compaction.
    const int archived_before = release == "v1.0.0" ? 1 : 0;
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
    CHECK(session_secret_empty(*db, session.id));
    const auto secret = sessions::secret(*db, session.id).value();
    CHECK(secret.size() == 32);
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
