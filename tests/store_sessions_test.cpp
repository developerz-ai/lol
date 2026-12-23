#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/usage.hpp"

#include "support/store_fakes.hpp"
#if defined(__linux__)
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#include <sqlite3.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::FakeClock;
using lol::store::test::TempDir;

namespace {

NewSession in_repo(const std::string& repo, std::optional<std::int64_t> parent = std::nullopt) {
    return NewSession{.parent_id = parent,
                      .cwd = repo + "/src",
                      .repo_root = repo,
                      .branch = "main",
                      .title = "",
                      .model = "m",
                      .models_json = "[]"};
}

UsageRow usage_of(std::int64_t session, std::int64_t in, std::optional<double> cost) {
    return UsageRow{.session_id = session,
                    .profile = "work",
                    .provider = "or",
                    .model = "m",
                    .tokens = {.in = in, .out = in / 2, .cached = in / 4},
                    .cost_usd = cost};
}

struct Fixture {
    TempDir dir;
    FakeClock clock;
    Db db = Db::open(dir.path() / "lol.db").value();
};

// A session with a message in it: the only kind a resume and retention count.
std::int64_t used(Fixture& f, const NewSession& session, const std::filesystem::path& locks = {}) {
    const auto id = sessions::create(f.db, session, f.clock.at(), locks).value().id;
    REQUIRE(messages::append(f.db, id, {.role = "user", .content_json = "{}"}, f.clock.at()));
    return id;
}

} // namespace

TEST_CASE("sessions: unknown ids are not_found errors", "[store]") {
    Fixture f;
    CHECK(sessions::get(f.db, 42).error().code == Code::not_found);
    CHECK(sessions::set_title(f.db, 42, "x").error().code == Code::not_found);
    CHECK(sessions::remove(f.db, 42).error().code == Code::not_found);
    CHECK(messages::append(f.db, 42, {.role = "user", .content_json = "{}"}, f.clock.at())
              .error()
              .code == Code::not_found);
    CHECK(messages::update(f.db, 42, "{}", true, {}, f.clock.at()).error().code == Code::not_found);
    CHECK(usage::record(f.db, usage_of(42, 1, 1.0), f.clock.at()).error().code == Code::not_found);
}

TEST_CASE("sessions: a subagent session needs an existing parent", "[store]") {
    Fixture f;
    auto orphan = sessions::create(f.db, in_repo("/r", 999), f.clock.at());
    REQUIRE_FALSE(orphan);
    CHECK(orphan.error().code == Code::sqlite); // foreign key
}

TEST_CASE("sessions: create, read back, scope is the repo root (else cwd)", "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    const Session s = sessions::get(f.db, id).value();
    CHECK(s.scope == "/r");
    CHECK(s.cwd == "/r/src");
    CHECK(s.status == "active");
    CHECK_FALSE(s.cost_usd);
    CHECK(scope_of("/tmp/x", "") == "/tmp/x");

    REQUIRE(sessions::set_title(f.db, id, "fix the parser"));
    REQUIRE(sessions::set_status(f.db, id, "done"));
    REQUIRE(sessions::set_model(f.db, id, "b", R"(["a","b"])"));
    const Session t = sessions::get(f.db, id).value();
    CHECK(t.title == "fix the parser");
    CHECK(t.status == "done");
    CHECK(t.model == "b");
    CHECK(t.models_json == R"(["a","b"])");
}

TEST_CASE("sessions: latest lists the newest first, by last use", "[store]") {
    Fixture f;
    const auto a = used(f, in_repo("/r"));
    f.clock.advance(std::chrono::seconds(1));
    const auto b = used(f, in_repo("/r"));
    f.clock.advance(std::chrono::seconds(1));
    REQUIRE(messages::append(f.db, a, {.role = "user", .content_json = "{}"}, f.clock.at()));
    const auto latest = sessions::latest(f.db, "/r").value();
    REQUIRE(latest.size() == 2);
    CHECK(latest[0].id == a);
    CHECK(latest[1].id == b);
    CHECK(sessions::latest(f.db, "/other").value().empty());
}

TEST_CASE("retention: 6 sessions in one repo leave the latest 4, usage totals unchanged",
          "[store]") {
    Fixture f;
    std::vector<std::int64_t> ids;
    for (int i = 0; i < 6; ++i) {
        const auto id = used(f, in_repo("/r"));
        ids.push_back(id);
        const auto sub = sessions::create(f.db, in_repo("/r", id), f.clock.at()).value().id;
        REQUIRE(usage::record(f.db, usage_of(id, 100, 0.5), f.clock.at()));
        REQUIRE(usage::record(f.db, usage_of(sub, 10, std::nullopt), f.clock.at()));
        REQUIRE(messages::append(f.db, sub, {.role = "user", .content_json = "{}"}, f.clock.at()));
        f.clock.advance(std::chrono::hours(1));
    }
    // An unrelated repo is untouched.
    (void)used(f, in_repo("/other"));
    f.clock.advance(std::chrono::days(8)); // past the week: the count decides (decision 020)
    REQUIRE(sessions::prune(f.db, "/r", f.clock.at()));

    const auto kept = sessions::latest(f.db, "/r", 10).value();
    REQUIRE(kept.size() == 4);
    CHECK(kept.back().id == ids[2]);
    CHECK(sessions::get(f.db, ids[0]).error().code == Code::not_found);
    CHECK(sessions::latest(f.db, "/other").value().size() == 1);

    const auto totals = usage::totals(f.db, f.clock.at() - std::chrono::days(30)).value();
    REQUIRE(totals.size() == 1);
    CHECK(totals[0].tokens.in == 6 * 110);
    CHECK(totals[0].tokens.out == 6 * 55);
    CHECK(totals[0].tokens.cached == 6 * 27);
    CHECK(totals[0].cost_usd == 3.0);

    // Children, messages and usage of pruned sessions are gone with them (cascade).
    SQLite::Statement orphans(f.db.raw(),
                              "SELECT (SELECT COUNT(*) FROM sessions WHERE scope = '/r'),"
                              " (SELECT COUNT(*) FROM messages), (SELECT COUNT(*) FROM usage)");
    REQUIRE(orphans.executeStep());
    CHECK(orphans.getColumn(0).getInt() == 8); // 4 kept + their 4 subagents
    CHECK(orphans.getColumn(1).getInt() == 9); // theirs, and the other repo's
    CHECK(orphans.getColumn(2).getInt() == 8);
}

TEST_CASE("retention: a start deletes nothing; prune reports the ids, subagents included",
          "[store]") {
    Fixture f;
    const auto first = used(f, in_repo("/r"));
    const auto sub = sessions::create(f.db, in_repo("/r", first), f.clock.at()).value().id;
    f.clock.advance(std::chrono::seconds(1));
    const auto second = used(f, in_repo("/r"));
    for (int i = 0; i < 3; ++i) {
        f.clock.advance(std::chrono::seconds(1));
        (void)used(f, in_repo("/r"));
    }
    f.clock.advance(std::chrono::days(8)); // past the week: the count decides (decision 020)
    REQUIRE(sessions::create(f.db, in_repo("/elsewhere"), f.clock.at()));
    REQUIRE(used(f, in_repo("/r")) > sub);
    CHECK(sessions::get(f.db, first)); // on the way to the first request: the day's job does it
    // Five older than the week, and the new one counts: two go.
    const auto pruned = sessions::prune(f.db, "/r", f.clock.at()).value();
    CHECK(pruned == std::vector<std::int64_t>{second, first, sub});
}

TEST_CASE("retention: an unfinished run outlives any number of finished sessions", "[store]") {
    Fixture f;
    const auto add = [&](std::string_view status, std::string_view run) {
        f.clock.advance(std::chrono::seconds(1));
        const auto made = sessions::create(f.db, in_repo("/r"), f.clock.at()).value();
        REQUIRE(sessions::set_status(f.db, made.id, status));
        REQUIRE(sessions::set_run(f.db, made.id, run));
        return made.id;
    };
    const auto open = add("active", R"({"run":{"goal":"days of work"},"todo":[]})");
    for (int i = 0; i < 20; ++i) {
        (void)add("done", R"({"todo":[{"text":"\"run\"","status":"done"}]})");
    }
    f.clock.advance(std::chrono::days(8)); // past the week: the count decides (decision 020)
    REQUIRE(sessions::prune(f.db, "/r", f.clock.at()));
    CHECK(sessions::get(f.db, open));
    // It is on the list to resume from, too, though 20 others are newer.
    const auto listed = sessions::latest(f.db, "/r").value();
    REQUIRE(listed.size() == 4);
    CHECK(listed.back().id == open);

    // What the user leaves behind does not stay for ever: newer unfinished runs push it out.
    std::vector<std::int64_t> newer;
    for (int i = 0; i < 4; ++i) {
        newer.push_back(add("paused", R"({"run":{"goal":"another"},"todo":[]})"));
    }
    REQUIRE(sessions::prune(f.db, "/r", f.clock.at()));
    CHECK(sessions::get(f.db, open).error().code == Code::not_found);
    for (const auto id : newer) {
        CHECK(sessions::get(f.db, id));
    }
}

TEST_CASE("retention: sessions held by live windows survive four newer sessions", "[store]") {
    Fixture f;
    const auto locks = f.dir.path() / "locks";
    // Two windows, each idle in a long tool call, hold the two oldest sessions.
    const auto first = used(f, in_repo("/r"), locks);
    auto first_lock = SessionLock::acquire(locks, first).value();
    f.clock.advance(std::chrono::seconds(1));
    const auto second = used(f, in_repo("/r"), locks);
    auto second_lock = SessionLock::acquire(locks, second).value();
    std::vector<std::int64_t> newer;
    for (int i = 0; i < 4; ++i) {
        f.clock.advance(std::chrono::seconds(1));
        newer.push_back(used(f, in_repo("/r"), locks));
    }
    CHECK(sessions::get(f.db, first));
    CHECK(sessions::get(f.db, second));

    // The first window exits: its session goes, the second window keeps its own.
    {
        const auto released = std::move(first_lock);
    }
    f.clock.advance(std::chrono::days(8)); // past the week: the count decides (decision 020)

    const auto pruned = sessions::prune(f.db, "/r", f.clock.at(), kSessionsKept, locks).value();
    CHECK(pruned == std::vector<std::int64_t>{first});
    CHECK(sessions::get(f.db, second));
    for (const auto id : newer) {
        CHECK(sessions::get(f.db, id));
    }
}

TEST_CASE("retention claims each candidate's lock until the delete commits", "[store]") {
    Fixture f;
    const auto locks = f.dir.path() / "locks";
    std::vector<std::int64_t> ids;
    for (int i = 0; i < 5; ++i) {
        ids.push_back(used(f, in_repo("/r"), locks));
        f.clock.advance(std::chrono::seconds(1));
    }
    f.clock.advance(std::chrono::days(8)); // past the week: the count decides (decision 020)
    const auto oldest = ids.front();
    const auto prune = [&](const std::filesystem::path& claimed_in) {
        return sessions::prune(f.db, "/r", f.clock.at(), kSessionsKept, claimed_in).value();
    };

    SECTION("a resume that locks first keeps its session") {
        auto resume = SessionLock::acquire(locks, oldest).value();
        CHECK(prune(locks).empty());
        CHECK(sessions::get(f.db, oldest));
    }
    SECTION("a resume that locks after the delete finds the row gone, and the claim is released") {
        CHECK(prune(locks) == std::vector<std::int64_t>{oldest});
        auto resume = SessionLock::acquire(locks, oldest);
        REQUIRE(resume.has_value()); // retention let go of it after the commit
        const auto row = sessions::get(f.db, oldest);
        REQUIRE_FALSE(row.has_value());
        CHECK(row.error().code == Code::not_found);
    }
    SECTION("without a locks dir nothing is claimed, so a held session can go") {
        auto resume = SessionLock::acquire(locks, oldest).value();
        CHECK(prune({}) == std::vector<std::int64_t>{oldest});
    }
}

TEST_CASE("retention: sessions nobody used cost no conversation and are not resumed", "[store]") {
    Fixture f;
    const auto locks = f.dir.path() / "locks";
    const auto talk = used(f, in_repo("/r"), locks);
    // What an earlier lol, or a killed one, left behind.
    for (int i = 0; i < 6; ++i) {
        f.clock.advance(std::chrono::seconds(1));
        REQUIRE(f.db.exec("INSERT INTO sessions (cwd, repo_root, scope, created_at, updated_at)"
                          " VALUES ('/r', '/r', '/r', 9999999999999, 9999999999999)"));
    }
    const auto listed = sessions::latest(f.db, "/r").value();
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].id == talk);

    // A lol just opened, with nothing asked of it yet, holds its own: that one stays.
    const auto opened = sessions::create(f.db, in_repo("/r"), f.clock.at(), locks).value();
    CHECK(sessions::prune(f.db, "/r", f.clock.at(), kSessionsKept, locks).value().size() == 6);
    CHECK(sessions::get(f.db, talk));
    CHECK(sessions::get(f.db, opened.id));
}

TEST_CASE("retention: a session used since it was listed stays", "[store]") {
    // Resumed, used and closed between the list and its turn: its lock is free again, its row is
    // not what retention looked at.
    Fixture f;
    std::vector<std::int64_t> ids;
    for (int i = 0; i < 7; ++i) {
        ids.push_back(used(f, in_repo("/r")));
        f.clock.advance(std::chrono::seconds(1));
    }
    f.clock.advance(std::chrono::days(8));

    struct Meddler {
        Db db;
        std::int64_t resumed = 0;
        TimePoint now;
        bool said = false;
    } other{
        .db = Db::open(f.dir.path() / "lol.db").value(), .resumed = ids[0], .now = f.clock.at()};

    // As the first victim's transaction begins.
    sqlite3_trace_v2(
        f.db.raw().getHandle(),
        SQLITE_TRACE_STMT,
        [](unsigned, void* context, void*, void* sql) -> int {
            auto& meddler = *static_cast<Meddler*>(context);
            if (std::string_view{static_cast<const char*>(sql)} == "BEGIN IMMEDIATE" &&
                meddler.resumed != 0) {
                const auto id = messages::append(meddler.db,
                                                 std::exchange(meddler.resumed, 0),
                                                 {.role = "user", .content_json = "{}"},
                                                 meddler.now);
                meddler.said = id.has_value();
            }
            return 0;
        },
        &other);
    const auto pruned = sessions::prune(f.db, "/r", f.clock.at()).value();
    sqlite3_trace_v2(f.db.raw().getHandle(), 0, nullptr, nullptr);
    CHECK(other.said);
    CHECK(pruned == std::vector<std::int64_t>{ids[2], ids[1]});
    CHECK(messages::list(f.db, ids[0]).value().size() == 2);
}

TEST_CASE("retention: a new session is locked before another lol can see it", "[store]") {
    Fixture f;
    const auto locks = f.dir.path() / "locks";
    const auto first = sessions::create(f.db, in_repo("/r"), f.clock.at(), locks).value();
    REQUIRE(first.lock.has_value());
    CHECK(SessionLock::held(locks, first.id));
    // A second lol in the same repo, both still empty.
    auto second = sessions::create(f.db, in_repo("/r"), f.clock.at(), locks).value();
    CHECK(sessions::prune(f.db, "/r", f.clock.at(), kSessionsKept, locks).value().empty());
    CHECK(sessions::get(f.db, first.id));

    // The second one leaves: its id is free for the next lol at once, the first is untouched.
    CHECK(sessions::remove_if_unused(f.db, second.id, second.lock).value());
    CHECK_FALSE(second.lock.has_value());
    const auto third = sessions::create(f.db, in_repo("/r"), f.clock.at(), locks).value();
    CHECK(third.id == second.id);
    CHECK(third.lock.has_value());
    CHECK(sessions::get(f.db, first.id));
}

TEST_CASE("sessions: a window whose session is gone does not keep new ones from starting",
          "[store]") {
    Fixture f;
    const auto locks = f.dir.path() / "locks";
    const auto talk = used(f, in_repo("/r"), locks);
    // Two windows hold the next ids with no row behind them.
    const auto gone = SessionLock::acquire(locks, talk + 1).value();
    const auto too = SessionLock::acquire(locks, talk + 2).value();
    const auto made = sessions::create(f.db, in_repo("/r"), f.clock.at(), locks).value();
    CHECK(made.id == talk + 3);
    CHECK(made.lock.has_value());
    CHECK(sessions::get(f.db, made.id));
    CHECK(sessions::get(f.db, talk));
    CHECK(sessions::get(f.db, talk + 1).error().code == Code::not_found);
}

TEST_CASE("sessions: one with a message or a run is never removed as unused", "[store]") {
    Fixture f;
    std::optional<SessionLock> lock;
    const auto talk = used(f, in_repo("/r"));
    CHECK_FALSE(sessions::remove_if_unused(f.db, talk, lock).value());
    // Killed before the first reply was saved: the goal is all there is.
    const auto run = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    REQUIRE(sessions::set_run(f.db, run, R"({"run":{"goal":"g"},"todo":[]})"));
    CHECK_FALSE(sessions::remove_if_unused(f.db, run, lock).value());
    CHECK(sessions::latest(f.db, "/r").value().size() == 2);
    CHECK(sessions::prune(f.db, "/r", f.clock.at()).value().empty());
}

TEST_CASE("counter caches equal SUM() over rows after 1k random inserts, with subagent rollup",
          "[store]") {
    Fixture f;
    std::vector<std::int64_t> ids;
    ids.push_back(sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id);
    std::mt19937 rng(7);
    for (int i = 0; i < 1000; ++i) {
        const auto pick = std::uniform_int_distribution<std::size_t>(0, ids.size() - 1)(rng);
        switch (std::uniform_int_distribution<int>(0, 9)(rng)) {
        case 0: // spawn a subagent under a random session (nesting up to many levels)
            ids.push_back(
                sessions::create(f.db, in_repo("/r", ids[pick]), f.clock.at()).value().id);
            break;
        case 1:
        case 2:
        case 3:
            REQUIRE(messages::append(
                f.db, ids[pick], {.role = "assistant", .content_json = "{}"}, f.clock.at()));
            break;
        default: {
            const auto in = std::uniform_int_distribution<std::int64_t>(0, 5000)(rng);
            const bool priced = std::uniform_int_distribution<int>(0, 3)(rng) != 0;
            REQUIRE(usage::record(
                f.db,
                usage_of(ids[pick],
                         in,
                         priced ? std::optional(static_cast<double>(in) * 1e-6) : std::nullopt),
                f.clock.at()));
        }
        }
    }
    // Recompute every cache from the rows; compare with what the inserts maintained.
    SQLite::Statement check(f.db.raw(), R"sql(
WITH RECURSIVE tree(root, id) AS (
    SELECT id, id FROM sessions
    UNION ALL SELECT tree.root, s.id FROM sessions s JOIN tree ON s.parent_id = tree.id)
SELECT s.id,
       s.message_count = (SELECT COUNT(*) FROM messages m WHERE m.session_id = s.id),
       s.tokens_in = (SELECT COALESCE(SUM(tokens_in), 0) FROM usage u WHERE u.session_id = s.id),
       s.tokens_out = (SELECT COALESCE(SUM(tokens_out), 0) FROM usage u WHERE u.session_id = s.id),
       s.tokens_cached = (SELECT COALESCE(SUM(tokens_cached), 0) FROM usage u WHERE u.session_id = s.id),
       s.tokens_subs = (SELECT COALESCE(SUM(u.tokens_in + u.tokens_out + u.tokens_cached), 0)
                        FROM tree t JOIN usage u ON u.session_id = t.id
                        WHERE t.root = s.id AND t.id != s.id),
       abs(COALESCE(s.cost_usd, -1) - COALESCE((SELECT SUM(u.cost_usd) FROM tree t
                        JOIN usage u ON u.session_id = t.id WHERE t.root = s.id), -1)) < 1e-9
FROM sessions s)sql");
    int rows = 0;
    while (check.executeStep()) {
        ++rows;
        INFO("session " << check.getColumn(0).getInt64());
        for (int col = 1; col <= 6; ++col) {
            CHECK(check.getColumn(col).getInt() == 1);
        }
    }
    CHECK(rows == static_cast<int>(ids.size()));
    CHECK(ids.size() > 50);
}

TEST_CASE("messages: clear empties one session, and seq starts over", "[store]") {
    Fixture f;
    const auto id = used(f, in_repo("/r"));
    const auto other = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    const NewMessage message{.role = "user", .content_json = "{}"};
    for (const auto session : {id, other}) {
        REQUIRE(messages::append(f.db, session, message, f.clock.at()));
    }
    REQUIRE(messages::clear(f.db, id));
    CHECK(messages::list(f.db, id).value().empty());
    CHECK(sessions::get(f.db, id).value().message_count == 0);
    CHECK(messages::list(f.db, other).value().size() == 1);
    REQUIRE(messages::append(f.db, id, message, f.clock.at()));
    CHECK(messages::list(f.db, id).value().at(0).seq == 1);
}

TEST_CASE("messages: seq follows insertion, partial ones are listed as partial", "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    REQUIRE(
        messages::append(f.db, id, {.role = "user", .content_json = R"({"t":1})"}, f.clock.at()));
    const auto m2 = messages::append(f.db,
                                     id,
                                     {.role = "assistant",
                                      .content_json = "null",
                                      .model = "m",
                                      .tokens = {},
                                      .complete = false},
                                     f.clock.at())
                        .value();
    auto list = messages::list(f.db, id).value();
    REQUIRE(list.size() == 2);
    CHECK(list[0].seq == 1);
    CHECK(list[1].seq == 2);
    CHECK_FALSE(list[1].complete);

    REQUIRE(messages::update(
        f.db, m2, R"({"t":2})", true, {.in = 5, .out = 6, .cached = 7}, f.clock.at()));
    list = messages::list(f.db, id).value();
    CHECK(list[1].complete);
    CHECK(list[1].content_json == R"({"t":2})");
    CHECK(list[1].tokens == Tokens{.in = 5, .out = 6, .cached = 7});
    CHECK(sessions::get(f.db, id).value().message_count == 2);
}

TEST_CASE("usage: totals include live rows and rollups, unknown costs stay unknown", "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    REQUIRE(usage::record(f.db, usage_of(id, 100, std::nullopt), f.clock.at()));
    auto totals = usage::totals(f.db, f.clock.at() - std::chrono::hours(1)).value();
    REQUIRE(totals.size() == 1);
    CHECK_FALSE(totals[0].cost_usd);
    CHECK_FALSE(sessions::get(f.db, id).value().cost_usd);

    REQUIRE(usage::record(f.db, usage_of(id, 100, 0.25), f.clock.at()));
    CHECK(sessions::get(f.db, id).value().cost_usd == 0.25);
    REQUIRE(sessions::remove(f.db, id));
    totals = usage::totals(f.db, f.clock.at() - std::chrono::hours(1)).value();
    REQUIRE(totals.size() == 1);
    CHECK(totals[0].tokens.in == 200);
    CHECK(totals[0].cost_usd == 0.25);
    CHECK(usage::totals(f.db, f.clock.at() + std::chrono::days(2)).value().empty());
}

TEST_CASE("a DB of 4 sessions x 500 messages stays under 20 MB", "[store][slow]") {
    Fixture f;
    // A realistic mix: mostly short turns, some tool results near the 50 KB truncation cap.
    const std::string small(1500, 'a');
    const std::string big(20000, 'b');
    for (int s = 0; s < 4; ++s) {
        const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
        auto txn = Txn::begin(f.db);
        REQUIRE(txn);
        for (int m = 0; m < 500; ++m) {
            const std::string body = std::format(R"({{"text":"{}"}})", m % 25 == 0 ? big : small);
            REQUIRE(messages::append(
                f.db, id, {.role = "assistant", .content_json = body}, f.clock.at()));
        }
        REQUIRE(txn->commit());
        f.clock.advance(std::chrono::minutes(1));
    }
    REQUIRE(f.db.exec("PRAGMA wal_checkpoint(TRUNCATE)"));
    CHECK(std::filesystem::file_size(f.db.path()) < 20U * 1024U * 1024U);
}

TEST_CASE("retention: an unfinished judged run under 14 days is kept beyond the cap", "[store]") {
    Fixture f;
    const auto add = [&](std::string_view status, std::string_view run) {
        f.clock.advance(std::chrono::seconds(1));
        const auto made = sessions::create(f.db, in_repo("/r"), f.clock.at()).value();
        REQUIRE(sessions::set_status(f.db, made.id, status));
        REQUIRE(sessions::set_run(f.db, made.id, run));
        return made.id;
    };
    constexpr std::string_view kJudged = R"({"run":{"goal":"days","judged":true},"todo":[]})";
    std::vector<std::int64_t> runs;
    for (int i = 0; i < 6; ++i) {
        runs.push_back(add("paused", kJudged));
    }
    std::vector<std::int64_t> finished;
    for (int i = 0; i < 6; ++i) {
        finished.push_back(add("done", R"({"todo":[]})"));
    }
    f.clock.advance(std::chrono::days(8)); // past the week: the count decides (decision 020)
    REQUIRE(sessions::prune(f.db, "/r", f.clock.at()));
    for (const auto id : runs) {
        CHECK(sessions::get(f.db, id)); // none counts against the 4
    }
    // The cap holds on the finished ones: 4 stay.
    int left = 0;
    for (const auto id : finished) {
        left += sessions::get(f.db, id) ? 1 : 0;
    }
    CHECK(left == 4);

    // Untouched for 15 days: the runs count again, and the newest 4 sessions stay.
    f.clock.advance(std::chrono::days(15));
    const auto pruned = sessions::prune(f.db, "/r", f.clock.at()).value();
    CHECK(pruned.size() == 6);
    CHECK(sessions::latest(f.db, "/r", 100).value().size() == 4);
}

TEST_CASE("retention: an unfinished run nobody judges is capped like any other", "[store]") {
    Fixture f;
    std::vector<std::int64_t> ids;
    for (int i = 0; i < 6; ++i) {
        f.clock.advance(std::chrono::seconds(1));
        const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
        REQUIRE(sessions::set_run(f.db, id, R"({"run":{"goal":"chat","judged":false}})"));
        ids.push_back(id);
    }
    // Past the week, what is left is the cap.
    f.clock.advance(std::chrono::days(8)); // past the week: the count decides (decision 020)
    REQUIRE(sessions::prune(f.db, "/r", f.clock.at()));
    CHECK(sessions::latest(f.db, "/r", 100).value().size() == 4);
    CHECK(sessions::get(f.db, ids.front()).error().code == Code::not_found);
}

TEST_CASE("archive: clear keeps what a compaction took out, once", "[store]") {
    Fixture f;
    const auto id = used(f, in_repo("/r")); // message "{}"
    const auto other = used(f, in_repo("/r"));
    REQUIRE(messages::append(
        f.db, id, {.role = "assistant", .content_json = R"({"a":1})"}, f.clock.at()));
    REQUIRE(messages::append(
        f.db,
        id,
        {.role = "assistant", .content_json = R"({"partial":1})", .complete = false},
        f.clock.at()));
    REQUIRE(messages::clear(f.db, id));
    auto archived = messages::archived(f.db, id).value();
    REQUIRE(archived.size() == 2); // a partial message is no part of the transcript
    CHECK(archived[0].content_json == "{}");
    CHECK(archived[1].content_json == R"({"a":1})");
    CHECK(archived[1].seq == 2);
    CHECK(messages::archived(f.db, other).value().empty());

    // The compacted history: a summary and the tail kept. The next compaction archives only the
    // summary and what came after; the tail is there already.
    for (const auto* json : {R"({"summary":1})", R"({"a":1})", R"({"b":2})"}) {
        REQUIRE(messages::append(f.db, id, {.role = "user", .content_json = json}, f.clock.at()));
    }
    REQUIRE(messages::clear(f.db, id));
    archived = messages::archived(f.db, id).value();
    REQUIRE(archived.size() == 4);
    CHECK(archived[2].content_json == R"({"summary":1})");
    CHECK(archived[3].content_json == R"({"b":2})");

    // It goes with its session.
    REQUIRE(sessions::remove(f.db, id));
    CHECK(f.db.raw()
              .execAndGet("SELECT COUNT(*) FROM messages_archive WHERE session_id = " +
                          std::to_string(id))
              .getInt() == 0);
}

TEST_CASE("archive: a message said twice at different points is archived twice", "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    const auto say = [&](std::string_view json) {
        REQUIRE(messages::append(
            f.db, id, {.role = "user", .content_json = std::string{json}}, f.clock.at()));
    };
    constexpr std::string_view kGoOn = R"({"text":"continue"})";
    say(kGoOn);
    say(R"({"text":"X"})");
    say(kGoOn);
    REQUIRE(messages::clear(f.db, id));
    // The compacted history: a summary and the kept tail (the last "continue"), then more work
    // that says "continue" again.
    say(R"({"summary":1})");
    say(kGoOn);
    say(kGoOn);
    say(R"({"text":"Y"})");
    REQUIRE(messages::clear(f.db, id));

    std::vector<std::string> texts;
    const auto archived =
        messages::archived(f.db, id); // named: the loop must not borrow a temporary
    REQUIRE(archived);
    for (const auto& m : archived.value()) {
        texts.push_back(m.content_json);
    }
    // The kept tail once; every other "continue" where it was said.
    CHECK(texts == std::vector<std::string>{std::string{kGoOn},
                                            R"({"text":"X"})",
                                            std::string{kGoOn},
                                            R"({"summary":1})",
                                            std::string{kGoOn},
                                            R"({"text":"Y"})"});
}

TEST_CASE("archive: a tail kept by several compactions is archived once", "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    const auto history = [&](std::initializer_list<std::string_view> said) {
        for (const auto text : said) {
            REQUIRE(messages::append(
                f.db,
                id,
                {.role = "user", .content_json = std::format(R"({{"t":"{}"}})", text)},
                f.clock.at()));
        }
        REQUIRE(messages::clear(f.db, id));
    };
    history({"A", "B", "C"});
    history({"S1", "B", "C", "D"}); // kept B C
    history({"S2", "C", "D", "E"}); // kept C D: C was kept twice
    std::vector<std::string> texts;
    const auto kept =
        messages::archived(f.db, id).value(); // named: the loop must not borrow a temporary
    for (const auto& m : kept) {
        texts.push_back(m.content_json);
    }
    CHECK(texts == std::vector<std::string>{R"({"t":"A"})",
                                            R"({"t":"B"})",
                                            R"({"t":"C"})",
                                            R"({"t":"S1"})",
                                            R"({"t":"D"})",
                                            R"({"t":"S2"})",
                                            R"({"t":"E"})"});
}

TEST_CASE("archive: an unchanged history cleared again and again adds no rows", "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    const auto rows = [&] {
        return f.db.raw()
            .execAndGet(
                std::format("SELECT COUNT(*) FROM messages_archive WHERE session_id = {}", id))
            .getInt();
    };
    int after_two = 0;
    for (int round = 0; round < 50; ++round) {
        for (const auto* json : {R"({"t":"A"})", R"({"t":"B"})"}) {
            REQUIRE(
                messages::append(f.db, id, {.role = "user", .content_json = json}, f.clock.at()));
        }
        REQUIRE(messages::clear(f.db, id));
        if (round == 1) {
            after_two = rows();
        }
    }
    CHECK(rows() == after_two); // the content once, the last batch's two aliases
    CHECK(messages::archived(f.db, id).value().size() == 2);
}

TEST_CASE("archive: the cap counts bytes, not characters", "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    std::string cjk;
    for (int i = 0; i < 1'000'000; ++i) {
        cjk += "\u4e2d"; // 中: 3 bytes in UTF-8, one character
    }
    for (int round = 0; round < 4; ++round) {
        REQUIRE(messages::append(
            f.db,
            id,
            {.role = "tool", .content_json = std::format(R"({{"n":{},"t":"{}"}})", round, cjk)},
            f.clock.at()));
        REQUIRE(messages::clear(f.db, id));
    }
    std::int64_t bytes = 0;
    const auto stored = messages::archived(f.db, id).value(); // named: no borrowed temporary
    for (const auto& m : stored) {
        bytes += static_cast<std::int64_t>(m.content_json.size());
    }
    CHECK(bytes <= kArchiveBytes); // 4 × 3 MB does not fit; counted in characters it would
    CHECK(bytes > 0);
}

TEST_CASE("archive: past the cap per session the oldest goes first", "[store]") {
    Fixture f;
    const auto id = used(f, in_repo("/r"));
    const auto other = used(f, in_repo("/r"));
    REQUIRE(messages::clear(f.db, other));
    const std::string big(std::size_t{1} << 20U, 'x'); // 1 MiB a message
    for (int round = 0; round < 12; ++round) {
        REQUIRE(messages::append(
            f.db,
            id,
            {.role = "tool", .content_json = std::format(R"({{"n":{},"t":"{}"}})", round, big)},
            f.clock.at()));
        REQUIRE(messages::clear(f.db, id));
    }
    const auto archived = messages::archived(f.db, id).value();
    std::int64_t bytes = 0;
    for (const auto& m : archived) {
        bytes += static_cast<std::int64_t>(m.content_json.size());
    }
    CHECK(bytes <= kArchiveBytes);
    REQUIRE(archived.size() >= 6);
    CHECK(archived.back().content_json.starts_with(R"({"n":11,)"));
    CHECK_FALSE(archived.front().content_json.starts_with(R"({"n":0,)"));
    CHECK(messages::archived(f.db, other).value().size() == 1); // another session's is its own
}

TEST_CASE("sessions: a sandbox without getrandom still gives a secret, stored or new",
          "[store][linux]") {
#if !defined(__linux__)
    SKIP("macOS has no seccomp: nothing makes the call fail");
#else
    Fixture f;
    const auto old = used(f, in_repo("/r"));
    const auto fresh = used(f, in_repo("/r"));
    const auto stored = sessions::secret(f.db, old).value();
    Child sandboxed([&] {
        std::array<sock_filter, 4> filter{
            sock_filter BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
            sock_filter BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getrandom, 0, 1),
            sock_filter BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
            sock_filter BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)};
        const sock_fprog program{.len = filter.size(), .filter = filter.data()};
        if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
            ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
            return 0; // this kernel has no such sandbox
        }
        auto db = Db::open(f.dir.path() / "lol.db").value();
        const auto made = sessions::secret(db, fresh);
        return sessions::secret(db, old) == stored && made && made->size() == 32 ? 0 : 1;
    });
    CHECK(sandboxed.wait() == 0);
#endif
}

TEST_CASE("sessions: secret is made on first ask, then the same, per session", "[store]") {
    Fixture f;
    CHECK(sessions::secret(f.db, 42).error().code == Code::not_found);
    const auto a = used(f, in_repo("/r"));
    const auto b = used(f, in_repo("/r"));
    const auto first = sessions::secret(f.db, a).value();
    CHECK(first.size() == 32); // 128 bits, hex
    CHECK(first.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(sessions::secret(f.db, a).value() == first);
    CHECK(sessions::secret(f.db, b).value() != first);
    const auto path = f.dir.path() / "lol.db";
    auto again = Db::open(path).value();
    CHECK(sessions::secret(again, a).value() == first); // a resume keeps the key
}

TEST_CASE("messages: text that is not UTF-8 is stored valid, U+FFFD in place", "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    const auto m =
        messages::append(
            f.db, id, {.role = "tool", .content_json = "{\"t\":\"caf\xe9\"}"}, f.clock.at())
            .value();
    REQUIRE(messages::update(f.db, m, "{\"t\":\"caf\xe9!\"}", true, Tokens{}, f.clock.at()));
    REQUIRE(messages::append(
        f.db, id, {.role = "user", .content_json = "{\"t\":\"\xff\"}"}, f.clock.at()));
    const auto stored = messages::list(f.db, id).value();
    REQUIRE(stored.size() == 2);
    CHECK(stored[0].content_json == "{\"t\":\"caf\xEF\xBF\xBD!\"}");
    CHECK(stored[1].content_json == "{\"t\":\"\xEF\xBF\xBD\"}");
    CHECK_FALSE(stored[0].repaired);
}

TEST_CASE(
    "messages: a row an older lol stored with bad bytes is read repaired until it is replaced",
    "[store]") {
    Fixture f;
    const auto id = sessions::create(f.db, in_repo("/r"), f.clock.at()).value().id;
    REQUIRE(messages::append(f.db, id, {.role = "user", .content_json = "{}"}, f.clock.at()));
    // A lone Latin-1 \xe9, as a lol before FT1 stored it.
    f.db.raw().exec("UPDATE messages SET content_json = CAST(X'7B2274223A22636166E9227D' AS TEXT)");
    const auto first = messages::list(f.db, id).value();
    REQUIRE(first.size() == 1);
    CHECK(first[0].repaired);
    CHECK(first[0].content_json == "{\"t\":\"caf\xEF\xBF\xBD\"}");
    // A resume that dies before it saved, or a bug report, leaves the next one the same to say:
    // what stands behind such a row was signed after other bytes.
    const auto second = messages::list(f.db, id).value();
    CHECK(second[0].repaired);
    CHECK(second[0].content_json == first[0].content_json);
    // The first save of the resumed session writes every row anew.
    REQUIRE(messages::clear(f.db, id));
    REQUIRE(messages::append(
        f.db, id, {.role = "user", .content_json = second[0].content_json}, f.clock.at()));
    CHECK_FALSE(messages::list(f.db, id).value()[0].repaired);
}

TEST_CASE("usage: a run's bill is what the session recorded after its mark, by model", "[store]") {
    Fixture f;
    const auto id = used(f, in_repo("/r"));
    const auto other = used(f, in_repo("/r"));
    CHECK(usage::newest(f.db, id).value() == 0);
    CHECK(usage::since(f.db, id, 0).value().empty());
    REQUIRE(usage::record(f.db, usage_of(id, 100, 0.5), f.clock.at()));
    const auto mark = usage::newest(f.db, id).value();
    CHECK(usage::since(f.db, id, mark).value().empty());

    // Another session's rows are no part of it, and their deletion hides none of its own: SQLite
    // gives out the highest id anew.
    REQUIRE(usage::record(f.db, usage_of(other, 1000, 9.0), f.clock.at()));
    REQUIRE(sessions::remove(f.db, other));
    auto worker = usage_of(id, 200, 0.25);
    worker.subagent = true;
    REQUIRE(usage::record(f.db, worker, f.clock.at()));
    REQUIRE(usage::record(f.db, usage_of(id, 20, 0.5), f.clock.at()));
    auto bill = usage::since(f.db, id, mark).value();
    REQUIRE(bill.size() == 1);
    CHECK(bill[0].tokens == Tokens{.in = 220, .out = 110, .cached = 55});
    CHECK(bill[0].cost_usd == 0.75);

    // One reply of unknown price, and the model's sum is unknown; another model's is not.
    REQUIRE(usage::record(f.db, usage_of(id, 4, std::nullopt), f.clock.at()));
    auto judge = usage_of(id, 8, 0.125);
    judge.model = "z";
    REQUIRE(usage::record(f.db, judge, f.clock.at()));
    bill = usage::since(f.db, id, mark).value();
    REQUIRE(bill.size() == 2);
    CHECK(bill[0].tokens.in == 224);
    CHECK_FALSE(bill[0].cost_usd);
    CHECK(bill[1].cost_usd == 0.125);
}

TEST_CASE("usage: a worker's usage on its lead's row counts as the subagents' share", "[store]") {
    Fixture f;
    const auto main = used(f, in_repo("/r"));
    const auto parent = used(f, in_repo("/p"));
    const auto child = sessions::create(f.db, in_repo("/p", parent), f.clock.at()).value().id;
    auto own = usage_of(main, 100, 0.5);
    auto worker = usage_of(main, 1000, 1.0);
    worker.subagent = true;
    REQUIRE(usage::record(f.db, own, f.clock.at()));
    REQUIRE(usage::record(f.db, worker, f.clock.at()));
    const auto row = sessions::get(f.db, main).value();
    CHECK(row.tokens == Tokens{.in = 100, .out = 50, .cached = 25});
    CHECK(row.tokens_subs == 1000 + 500 + 250); // what the status event says
    CHECK(row.cost_usd == 1.5);
    // On a subagent's own row it is that row's own, and its lead's share, as before.
    auto nested = usage_of(child, 10, std::nullopt);
    nested.subagent = true;
    REQUIRE(usage::record(f.db, nested, f.clock.at()));
    CHECK(sessions::get(f.db, child).value().tokens_subs == 17);
    CHECK(sessions::get(f.db, parent).value().tokens_subs == 17);
}

TEST_CASE("retention: everything used in the last week stays, then the latest 4", "[store]") {
    Fixture f;
    // Ten windows in an hour (four quick `lol -p` among them): none of them goes.
    std::vector<std::int64_t> ids;
    for (int i = 0; i < 10; ++i) {
        ids.push_back(used(f, in_repo("/r")));
        f.clock.advance(std::chrono::minutes(6));
    }
    CHECK(sessions::prune(f.db, "/r", f.clock.at()).value().empty());
    CHECK(sessions::latest(f.db, "/r").value().size() == 10); // all of them can be resumed

    // Six days later one more is used: all eleven are still in the week.
    f.clock.advance(std::chrono::days(6));
    const auto later = used(f, in_repo("/r"));
    CHECK(sessions::latest(f.db, "/r").value().size() == 11);

    // Past the week the latest 4 stay: `later` and the three newest of the ten.
    f.clock.advance(std::chrono::days(2));
    const auto pruned = sessions::prune(f.db, "/r", f.clock.at()).value();
    CHECK(pruned.size() == 7);
    const auto kept = sessions::latest(f.db, "/r").value();
    REQUIRE(kept.size() == 4);
    CHECK(kept[0].id == later);
    CHECK(kept[3].id == ids[7]);
}

TEST_CASE("sessions: where a session runs (cwd, branch) follows a resume", "[store]") {
    Fixture f;
    const auto id = used(f, in_repo("/r"));
    CHECK(sessions::get(f.db, id).value().branch == "main");
    REQUIRE(sessions::set_place(f.db, id, "/r", "feat/x"));
    const auto row = sessions::get(f.db, id).value();
    CHECK(row.cwd == "/r");
    CHECK(row.branch == "feat/x");
    CHECK(row.scope == "/r"); // the repo, unchanged
    CHECK(sessions::set_place(f.db, 999, "/r", "").error().code == Code::not_found);
}
