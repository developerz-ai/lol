// lol.db after a year: no statement the store runs reads a whole table to find a session's rows.
#include "lol/store/db.hpp"
#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/places.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/typed.hpp"
#include "lol/store/usage.hpp"

#include "support/store_fakes.hpp"
#include <sqlite3.h>

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::store;
using lol::store::test::FakeClock;
using lol::store::test::paths_of;
using lol::store::test::read_file;
using lol::store::test::TempDir;
using lol::store::test::write_file;
using namespace std::chrono_literals;

namespace {

constexpr std::array<std::string_view, 5> kVerbs{"SELECT", "INSERT", "UPDATE", "DELETE", "WITH"};

// Every statement a connection runs while this lives, as it was written.
class Statements {
public:
    explicit Statements(Db& db) : db_(db.raw().getHandle()) {
        sqlite3_trace_v2(
            db_,
            SQLITE_TRACE_STMT,
            [](unsigned /*event*/, void* self, void* statement, void* /*text*/) {
                const char* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
                if (sql != nullptr) {
                    static_cast<Statements*>(self)->seen_.insert(sql);
                }
                return 0;
            },
            this);
    }

    Statements(const Statements&) = delete;
    Statements& operator=(const Statements&) = delete;
    Statements(Statements&&) = delete;
    Statements& operator=(Statements&&) = delete;

    ~Statements() { sqlite3_trace_v2(db_, 0, nullptr, nullptr); }

    // The work itself: no pragma, no transaction.
    [[nodiscard]] std::vector<std::string> work() const {
        std::vector<std::string> out;
        std::ranges::copy_if(seen_, std::back_inserter(out), [](std::string_view sql) {
            return std::ranges::any_of(kVerbs, [&](auto verb) { return sql.starts_with(verb); });
        });
        return out;
    }

private:
    sqlite3* db_;
    std::set<std::string> seen_;
};

using Macros = std::map<std::string, std::string, std::less<>>;

// A statement as the source has it.
struct Written {
    std::vector<std::string> pieces{""}; // a macro that takes arguments stands between two
    bool whole = false;                  // the last piece is the statement's end

    [[nodiscard]] bool ran_as(std::string_view sql) const {
        for (const auto& piece : pieces) {
            const auto at = sql.find(piece);
            if (at == std::string_view::npos) {
                return false;
            }
            sql.remove_prefix(at + piece.size());
        }
        return !whole || sql.empty();
    }
};

// The literals from `at` on, joined, with what the macros between them stand for.
Written read_sql(std::string_view text, std::size_t at, const Macros& macros) {
    Written out;
    while ((at = text.find_first_not_of(" \\\n", at)) != std::string_view::npos) {
        if (text[at] == '"') {
            const auto close = text.find('"', at + 1);
            out.pieces.back() += text.substr(at + 1, close - at - 1);
            at = close + 1;
            continue;
        }
        const auto end = text.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_", at);
        const auto name = text.substr(at, end - at);
        if (!name.starts_with("LOL_")) {
            out.whole = !out.pieces.back().empty() && std::string_view{");,:"}.contains(text[at]);
            break;
        }
        if (const auto macro = macros.find(name); macro != macros.end()) {
            out.pieces.back() += macro->second;
        } else {
            out.pieces.emplace_back();
        }
        at = end;
    }
    return out;
}

// Each statement that src/lol/store has: it starts with a verb and goes on from no other literal.
std::vector<Written> written() {
    std::vector<std::string> sources;
    for (const auto& file : std::filesystem::directory_iterator(
             std::filesystem::path{LOL_SOURCE_DIR} / "src" / "lol" / "store")) {
        sources.push_back(read_file(file.path()));
    }
    Macros macros;
    constexpr std::string_view kDefine = "#define ";
    for (int pass = 0; pass < 2; ++pass) { // one may be made of others
        for (const std::string_view text : sources) {
            for (auto at = text.find(kDefine); at != text.npos; at = text.find(kDefine, at + 1)) {
                const auto from = at + kDefine.size();
                const auto end = text.find_first_of(" (\n", from);
                if (const auto body = read_sql(text, end, macros);
                    body.pieces.size() == 1 && !body.pieces[0].empty()) {
                    macros[std::string{text.substr(from, end - from)}] = body.pieces[0];
                }
            }
        }
    }
    std::vector<Written> out;
    for (const std::string_view text : sources) {
        for (const auto verb : kVerbs) {
            const auto start = std::format("\"{} ", verb);
            for (auto at = text.find(start); at != text.npos; at = text.find(start, at + 1)) {
                if (text[text.find_last_not_of(" \\\n", at - 1)] != '"') {
                    out.push_back(read_sql(text, at, macros));
                }
            }
        }
    }
    return out;
}

// May a plan read this from end to end?
bool stays_small(std::string_view what) {
    constexpr std::array<std::string_view, 7> kSmall{
        // What the statement itself found before: the sessions above or below one.
        "CONSTANT",
        "up",
        "down",
        "tree",
        // A row for each program that runs now.
        "procs",
        "heavy_slots",
        "heavy_queue",
    };
    return what.starts_with("(subquery-") || std::ranges::contains(kSmall, what);
}

// The steps of a statement's plan that read all of a table or an index that grows, or every session
// there is to find those of one repo.
std::vector<std::string> whole_reads(Db& db, const std::string& sql) {
    // Every repo a session was started in: the daily maintenance alone asks (0.8 ms with 2,000).
    if (sql.starts_with("SELECT DISTINCT repo_root")) {
        return {};
    }
    std::vector<std::string> out;
    SQLite::Statement plan(db.raw(), "EXPLAIN QUERY PLAN " + sql);
    while (plan.executeStep()) {
        const auto step = plan.getColumn(3).getString();
        const bool scan = step.starts_with("SCAN ") &&
                          !stays_small(std::string_view{step}.substr(5, step.find(' ', 5) - 5));
        if (scan || (sql.contains("scope = ") && step.contains("INDEX sessions_by_parent"))) {
            out.push_back(step);
        }
    }
    return out;
}

// What a day with lol asks of its store.
void a_day(Db& db, const FakeClock& clock, const Paths& paths, std::int64_t old) {
    const auto made =
        sessions::create(db, {.cwd = "/r1", .repo_root = "/r1"}, clock.at(), paths.locks());
    REQUIRE(made.has_value());
    const auto id = made->id;
    const auto sub = sessions::create(db, {.parent_id = id, .cwd = "/r1"}, clock.at()).value().id;
    for (const auto session : {id, sub}) {
        const auto message =
            messages::append(db, session, {.role = "user", .content_json = "{}"}, clock.at());
        REQUIRE(message.has_value());
        REQUIRE(messages::update(db, *message, "{}", true, {}, clock.at()));
        REQUIRE(usage::record(db,
                              {.session_id = session,
                               .profile = "p",
                               .provider = "v",
                               .model = "m",
                               .tokens = {},
                               .cost_usd = {}},
                              clock.at()));
    }
    REQUIRE(typed::add(db, id, "/r1", "[]"));
    REQUIRE(typed::lines(db, "/r1"));
    REQUIRE(sessions::set_run(db, id, "{}"));
    REQUIRE(sessions::set_status(db, id, "done"));
    REQUIRE(sessions::set_title(db, id, "t"));
    REQUIRE(sessions::set_model(db, id, "m", "[]"));
    REQUIRE(sessions::set_place(db, id, "/r1", "main"));
    REQUIRE(sessions::get(db, id));
    REQUIRE(sessions::secret(db, id));
    REQUIRE(sessions::latest(db, "/r1", 1));
    REQUIRE(sessions::latest(db, "/r1"));
    REQUIRE(sessions::children(db, id));
    REQUIRE(sessions::held(db, paths.locks()));
    REQUIRE(sessions::scopes(db));
    REQUIRE(messages::list(db, old));
    REQUIRE(messages::clear(db, old));
    REQUIRE(messages::archived(db, old));
    REQUIRE(usage::newest(db, id));
    REQUIRE(usage::since(db, id, 0));
    REQUIRE(usage::totals(db, clock.at() - 24h));
    REQUIRE(sessions::prune(db, "/r2", clock.at()));
    REQUIRE(sessions::remove(db, old));
    {
        // A window whose session was deleted under it still holds the next id.
        const auto window = SessionLock::acquire(paths.locks(), sub + 1).value();
        auto unused = sessions::create(db, {.cwd = "/r1"}, clock.at(), paths.locks()).value();
        CHECK(unused.id == sub + 2);
        CHECK(sessions::remove_if_unused(db, unused.id, unused.lock).value());
    }
    REQUIRE(kv::set(db, "k", "v"));
    REQUIRE(kv::get(db, "k"));
    REQUIRE(kv::erase(db, "k"));
    REQUIRE(procs::record(db, self(), 1, {}, "bash", clock.at()));
    REQUIRE(procs::orphans(db, clock.at() + 1h)); // recorded before this boot: forgotten
    {
        auto ticket =
            heavy::Ticket::enqueue(db, {.repo = "/r1", .cmd = "make"}, 1, clock.at()).value();
        REQUIRE(ticket.ahead());
        REQUIRE(ticket.held_by());
        const auto slot = ticket.try_take(clock.at()).value();
        REQUIRE(heavy::holders(db));
    }
    REQUIRE(typed::of_session(db, old, 1024));
    REQUIRE(places::note(db, paths.home.string()));
    REQUIRE(kv::set(
        db, "place:/gone", kv::get(db, "place:" + paths.home.string()).value().value_or("")));
    REQUIRE(kv::erase(db, "place:" + paths.home.string()));
    CHECK(places::adopt(db, paths.home.string(), paths.locks()).value() == "/gone");
    REQUIRE(places::sessions_of_gone(db, 5));
    REQUIRE(places::move_session(db, id, "/r1", "/r1", "/r1"));
    write_file(paths.cache / "old.log", "x"); // the open sessions' messages are asked for it
    for (const auto& job : Maintenance(db, paths, clock.now()).run({})) {
        INFO(job.job);
        CHECK_FALSE(job.error);
    }
}

// `sessions` top-level ones and a fifth more subagents, over 40 repos and a year up to `now`, with
// `messages` and `usage` rows each, and a typed line for each message.
void fill(Db& db, TimePoint now, int sessions, int messages, int usage) {
    constexpr std::int64_t kYearMs = std::int64_t{365} * 86'400'000;
    const auto start = to_ms(now) - kYearMs;
    REQUIRE(db.exec(std::format(
        "BEGIN;"
        "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < {0})"
        " INSERT INTO sessions (id, parent_id, cwd, repo_root, scope, created_at, updated_at,"
        " status, message_count, run_json)"
        " SELECT i, CASE WHEN i % 6 = 0 THEN i - 1 END, '/r' || (i / 6 % 40),"
        " '/r' || (i / 6 % 40), '/r' || (i / 6 % 40), {1} + i * {2}, {1} + i * {2},"
        " CASE WHEN i % 3 = 0 THEN 'done' ELSE 'active' END, {3},"
        " '{{\"run\":{{\"goal\":\"g\",\"judged\":true}}}}' FROM n;"
        "WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i < {0} * {3} - 1)"
        " INSERT INTO messages (session_id, seq, role, content_json, created_at)"
        " SELECT i / {3} + 1, i % {3} + 1, 'user', '{{\"text\":\"' || i || '\"}}', 0 FROM n;"
        "WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i < {0} * {4} - 1)"
        " INSERT INTO usage (session_id, profile, provider, model, tokens_in, tokens_out,"
        " tokens_cached, cost_usd, at)"
        " SELECT i / {4} + 1, 'p', 'v', 'm' || (i % 7), 1, 1, 1, 0.5, {1} + i / {4} * {2} FROM n;"
        "INSERT INTO typed (session_id, repo, line_json)"
        " SELECT m.session_id, s.scope, m.content_json FROM messages m"
        " JOIN sessions s ON s.id = m.session_id ORDER BY m.id;"
        "COMMIT",
        sessions,
        start,
        kYearMs / sessions,
        messages,
        usage)));
}

} // namespace

TEST_CASE("scale: no statement of the store reads a whole table", "[store]") {
    const TempDir dir;
    const auto paths = paths_of(dir);
    FakeClock clock;
    clock.past_the_files(std::chrono::days(30));
    auto db = Db::open(paths.db()).value();
    fill(db, clock.at(), 12, 2, 2);
    REQUIRE(messages::clear(db, 3));
    // An older lol took statistics of this young lol.db, and another window goes by them.
    REQUIRE(db.exec("PRAGMA optimize = 0x10002"));
    auto window = Db::open(paths.db()).value();
    REQUIRE(typed::lines(window, "/r1"));
    std::vector<std::string> statements;
    {
        const Statements seen(db);
        a_day(db, clock, paths, 7);
        statements = seen.work();
    }
    REQUIRE(typed::lines(window, "/r1")); // the day's maintenance dropped them: it sees that here
    for (const auto& sql : statements) {
        INFO(sql);
        CHECK(whole_reads(window, sql) == std::vector<std::string>{});
    }
    // And those are all there are. A new one: have a_day() run it.
    for (const auto& statement : written()) {
        CAPTURE(statement.pieces, statement.whole);
        const auto& sql = statement.pieces[0];
        CHECK((std::ranges::any_of(statements,
                                   [&](const auto& ran) { return statement.ran_as(ran); }) ||
               sql == "SELECT count(*) FROM sqlite_master" || // Db::open_to_read, no table of ours
               // Only for a damaged lol.db (tests/store_property_test.cpp); by the same index as
               // the messages themselves.
               sql == "SELECT id, seq FROM messages WHERE session_id = ? ORDER BY seq"));
    }
}

TEST_CASE("scale: what a deleted session takes with it is found by an index", "[store]") {
    // ON DELETE CASCADE looks for the children of every session deleted.
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    int children = 0;
    for (const char* table : {"sessions", "messages", "messages_archive", "usage", "typed"}) {
        INFO(table);
        SQLite::Statement keys(db.raw(),
                               "SELECT \"from\" FROM pragma_foreign_key_list(?) WHERE"
                               " \"table\" = 'sessions'");
        keys.bind(1, table);
        REQUIRE(keys.executeStep());
        ++children;
        SQLite::Statement index(db.raw(),
                                "SELECT 1 FROM pragma_index_list(?1) AS l,"
                                " pragma_index_info(l.name) AS c"
                                " WHERE c.seqno = 0 AND c.name = ?2 AND l.partial = 0");
        index.bind(1, table);
        index.bind(2, keys.getColumn(0).getString());
        CHECK(index.executeStep());
    }
    CHECK(children == 5);
}

TEST_CASE("scale: a step saves its own rows, after 5,000 messages as after 5", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    const auto path = dir.path() / "lol.db";
    auto db = Db::open(path).value();
    fill(db, clock.at(), 1, 5'000, 1);
    const auto fresh = sessions::create(db, {.cwd = "/new"}, clock.at())->id;
    // As Session::save_messages does it: a reply, the result of its call, and the run's record.
    const std::string content(2'700, 'x');
    const auto step = [&](std::int64_t id, int nth) {
        REQUIRE(db.exec("PRAGMA wal_checkpoint(TRUNCATE)"));
        const auto rows = sqlite3_total_changes64(db.raw().getHandle());
        {
            auto txn = Txn::begin(db).value();
            for (const char* role : {"assistant", "tool"}) {
                REQUIRE(
                    messages::append(db, id, {.role = role, .content_json = content}, clock.at()));
            }
            REQUIRE(
                sessions::set_run(db, id, std::string(5'000 + static_cast<std::size_t>(nth), 'r')));
            REQUIRE(txn.commit());
        }
        // The two messages, and the session's row with each and with the record.
        CHECK(sqlite3_total_changes64(db.raw().getHandle()) - rows == 5);
        // All it wrote is in the WAL, which was empty: pages of 4 KiB, with a header each. Nine or
        // ten, and a few more where a full page of a table or an index was split.
        CHECK(std::filesystem::file_size(path.string() + "-wal") / 4'096 <= 16);
    };
    for (int nth = 0; nth < 20; ++nth) {
        step(fresh, nth);
        step(1, nth);
    }
    CHECK(sessions::get(db, 1).value().message_count == 5'040);
}

TEST_CASE("scale: 5,000 sessions and 600,000 rows: what a turn asks stays small", "[store][slow]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    fill(db, clock.at(), 5'000, 100, 20);

    // In steps of SQLite's machine: the same on any computer, however busy. A thousand of them
    // are about 0.1 ms.
    const auto steps_of = [&](auto&& work) {
        constexpr int kEvery = 100;
        std::int64_t steps = 0;
        sqlite3_progress_handler(
            db.raw().getHandle(),
            kEvery,
            [](void* count) {
                *static_cast<std::int64_t*>(count) += kEvery;
                return 0;
            },
            &steps);
        work();
        sqlite3_progress_handler(db.raw().getHandle(), 0, nullptr, nullptr);
        return steps;
    };
    const auto id = sessions::create(db, {.cwd = "/new"}, clock.at())->id;
    CHECK(steps_of([&] {
              REQUIRE(messages::append(db, id, {.role = "user", .content_json = "{}"}, clock.at()));
          }) <= 1'000);
    CHECK(steps_of([&] {
              REQUIRE(usage::record(db,
                                    {.session_id = id,
                                     .profile = "p",
                                     .provider = "v",
                                     .model = "m",
                                     .tokens = {},
                                     .cost_usd = {}},
                                    clock.at()));
          }) <= 1'000);
    CHECK(steps_of([&] { REQUIRE(usage::newest(db, id)); }) <= 1'000);
    CHECK(steps_of([&] { REQUIRE(usage::since(db, id, 0)); }) <= 1'000);
    // On the way to a new session's first request.
    CHECK(steps_of([&] { REQUIRE(sessions::latest(db, "/r1", 1).value().size() == 1); }) <= 200);
    CHECK(sessions::latest(db, "/r1", 1).value().front().id ==
          sessions::latest(db, "/r1").value().front().id);
    // Asked before each run; by the lock files, not the sessions.
    const auto locks = paths_of(dir).locks();
    const auto open = SessionLock::acquire(locks, 7).value();
    CHECK(steps_of([&] { REQUIRE(sessions::held(db, locks).value().size() == 1); }) <= 200);
    CHECK(steps_of([&] { REQUIRE(messages::list(db, 77).value().size() == 100); }) <= 3'000);
    // ↑, with 500,000 lines of 40 repos there, and in a repo that has none.
    CHECK(steps_of([&] { REQUIRE(typed::lines(db, "/r1").value().size() == typed::kLines); }) <=
          3'000);
    CHECK(steps_of([&] { REQUIRE(typed::lines(db, "/none").value().empty()); }) <= 200);

    // And retention over a year of one repo leaves its week, its 4 and its unfinished runs, and
    // the bill whole.
    REQUIRE(sessions::prune(db, "/r1", clock.at()));
    const auto left = sessions::latest(db, "/r1").value().size();
    CHECK(left >= 4);
    CHECK(left <= 12);
    CHECK(db.raw()
              .execAndGet("SELECT COUNT(*) FROM messages WHERE session_id NOT IN"
                          " (SELECT id FROM sessions)")
              .getInt() == 0);
    const auto totals = usage::totals(db, TimePoint{}).value();
    std::int64_t in = 0;
    for (const auto& t : totals) {
        in += t.tokens.in;
    }
    CHECK(in == std::int64_t{5'000} * 20);
}
