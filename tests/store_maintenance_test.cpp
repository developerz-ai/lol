#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"

#include "support/store_fakes.hpp"
#include <sqlite3.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <stop_token>
#include <string_view>
#include <thread>

using namespace lol::store;
using lol::store::test::FakeClock;
using lol::store::test::git;
using lol::store::test::make_repo;
using lol::store::test::set_mtime;
using lol::store::test::TempDir;
using lol::store::test::write_file;

namespace fs = std::filesystem;

namespace {

struct Fixture {
    TempDir dir;
    FakeClock clock;
    Paths paths = lol::store::test::paths_of(dir);
    Db db = Db::open(paths.db()).value();
    Maintenance maintenance{db, paths, clock.now()};

    std::int64_t session_in(const fs::path& repo) {
        const auto id =
            sessions::create(db, {.cwd = repo.string(), .repo_root = repo.string()}, clock.at())
                .value()
                .id;
        REQUIRE(messages::append(db, id, {.role = "user", .content_json = "{}"}, clock.at()));
        return id;
    }
};

} // namespace

TEST_CASE("maintenance: every job is safe on an empty DB and a home with nothing in it",
          "[store]") {
    Fixture f;
    for (int pass = 0; pass < 2; ++pass) { // idempotent: the second pass finds nothing to do
        for (const JobResult& job : f.maintenance.run()) {
            INFO(job.job << ": " << (job.error ? job.error->message : job.summary));
            CHECK_FALSE(job.error);
        }
    }
}

TEST_CASE("maintenance: claim runs once per 24 h, across processes sharing the DB", "[store]") {
    Fixture f;
    CHECK(f.maintenance.claim().value());
    CHECK_FALSE(f.maintenance.claim().value());
    Maintenance other(f.db, f.paths, f.clock.now());
    CHECK_FALSE(other.claim().value());
    f.clock.advance(std::chrono::hours(23));
    CHECK_FALSE(f.maintenance.claim().value());
    f.clock.advance(std::chrono::hours(2));
    CHECK(other.claim().value());
    CHECK_FALSE(f.maintenance.claim().value());
}

TEST_CASE("maintenance: sessions keeps the latest 4 and drops repos that are gone", "[store]") {
    Fixture f;
    const fs::path kept = f.dir.path() / "kept";
    const fs::path gone = f.dir.path() / "gone";
    fs::create_directories(kept);
    fs::create_directories(gone);
    // Insert 6 directly, as an older lol without retention would have left them.
    for (int i = 0; i < 6; ++i) {
        REQUIRE(f.db.exec(
            std::format("INSERT INTO sessions (cwd, repo_root, scope, created_at, updated_at,"
                        " message_count) VALUES ('{0}', '{0}', '{0}', {1}, {1}, 1)",
                        kept.string(),
                        i)));
    }
    f.session_in(gone);
    fs::remove_all(gone);

    auto done = f.maintenance.sessions();
    REQUIRE(done);
    CHECK(sessions::latest(f.db, kept.string(), 10).value().size() == 4);
    CHECK(sessions::latest(f.db, gone.string(), 10).value().empty());
    CHECK(f.maintenance.sessions().value() == "pruned 0 sessions, dropped 0 of deleted dirs");
}

TEST_CASE("maintenance: a window still open in a deleted dir keeps its session", "[store]") {
    Fixture f;
    const fs::path gone = f.dir.path() / "gone";
    fs::create_directories(gone);
    const auto id = f.session_in(gone);
    fs::remove_all(gone);
    {
        const auto window = SessionLock::acquire(f.paths.locks(), id).value();
        REQUIRE(f.maintenance.sessions());
        CHECK(sessions::get(f.db, id));
    }
    REQUIRE(f.maintenance.sessions());
    CHECK(sessions::get(f.db, id).error().code == Code::not_found);
}

TEST_CASE("maintenance: ~/.lol/snap of an earlier lol is never touched", "[store]") {
    Fixture f;
    const auto old = f.paths.lol_dir() / "snap" / "900";
    write_file(old / "1", "old bytes");
    write_file(old / "1.json", R"({"agent":"main","step":"1.1","path":"/r/a","mode":420})");
    set_mtime(old / "1", f.clock.at() - std::chrono::days(400));
    for (const JobResult& job : f.maintenance.run()) {
        INFO(job.job);
        CHECK_FALSE(job.error);
    }
    CHECK(fs::exists(old / "1"));
    CHECK(fs::exists(old / "1.json"));
}

TEST_CASE("maintenance: scratch deletes only old files, only inside tmp/lol and the cache",
          "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    f.session_in(repo);
    const auto old = f.clock.at() - std::chrono::days(8);
    const auto fresh = f.clock.at() - std::chrono::days(1);

    const fs::path scratch = repo / "tmp" / "lol";
    write_file(scratch / "out" / "old.log", "x");
    write_file(scratch / "out" / "new.log", "x");
    write_file(scratch / "clones" / "a" / "old.txt", "x");
    write_file(scratch / "kept" / "theirs.txt", "x"); // moved there instead of deleted (09)
    write_file(repo / "tmp" / "keep-me.txt", "x");    // tmp/ but not tmp/lol/
    write_file(repo / "src" / "old-source.cpp", "x"); // the repo itself
    write_file(f.dir.path() / "outside" / "old.txt", "x");
    fs::create_directory_symlink(f.dir.path() / "outside", scratch / "escape");
    write_file(f.paths.cache / "abc" / "old.bin", "x");
    for (const fs::path& p : {scratch / "out" / "old.log",
                              scratch / "clones" / "a" / "old.txt",
                              scratch / "kept" / "theirs.txt",
                              repo / "tmp" / "keep-me.txt",
                              repo / "src" / "old-source.cpp",
                              f.dir.path() / "outside" / "old.txt",
                              f.paths.cache / "abc" / "old.bin"}) {
        set_mtime(p, old);
    }
    set_mtime(scratch / "out" / "new.log", fresh);
    set_mtime(scratch / "escape", fresh);

    auto done = f.maintenance.scratch();
    REQUIRE(done);
    CHECK(*done == "removed 3 scratch files");
    CHECK_FALSE(fs::exists(scratch / "out" / "old.log"));
    CHECK(fs::exists(scratch / "out" / "new.log"));
    CHECK_FALSE(fs::exists(scratch / "clones")); // emptied dirs go too
    CHECK(fs::exists(scratch / "kept" / "theirs.txt"));
    CHECK(fs::exists(repo / "tmp" / "keep-me.txt"));
    CHECK(fs::exists(repo / "src" / "old-source.cpp"));
    CHECK(fs::exists(f.dir.path() / "outside" / "old.txt"));
    CHECK(fs::is_symlink(scratch / "escape"));
    CHECK_FALSE(fs::exists(f.paths.cache / "abc" / "old.bin"));
    CHECK(f.maintenance.scratch().value() == "removed 0 scratch files");
}

TEST_CASE("maintenance: no job touches the logs directory, the logger keeps its own five files",
          "[store]") {
    Fixture f;
    const std::vector<std::string> names{"lol.log",
                                         "lol.1.log",
                                         "lol.2.log",
                                         "lol.3.log",
                                         "lol.4.log",
                                         "notes.txt",
                                         "crash.log",
                                         "lol.log.bak"};
    for (const auto& name : names) {
        write_file(f.paths.logs() / name, "x");
        set_mtime(f.paths.logs() / name, f.clock.at() - std::chrono::days(30));
    }
    for (const auto& job : f.maintenance.run()) {
        INFO(job.job);
        CHECK_FALSE(job.error.has_value());
    }
    for (const auto& name : names) {
        INFO(name);
        CHECK(fs::exists(f.paths.logs() / name));
    }
}

TEST_CASE("maintenance: heavy frees rows of dead pids, keeps live ones", "[store]") {
    Fixture f;
    auto live =
        heavy::Ticket::enqueue(f.db, {.repo = "/r", .cmd = "live"}, 1, f.clock.at()).value();
    REQUIRE(f.db.exec(
        std::format("INSERT INTO heavy_slots (pid, pid_start, host, repo, cmd, started_at)"
                    " VALUES (1073741822, 1, '{}', '/r', 'dead', 0)",
                    hostname())));
    CHECK(f.maintenance.heavy().value() == "freed 1 dead heavy rows");
    CHECK(live.ahead().value() == 0);
    CHECK(f.db.raw().execAndGet("SELECT COUNT(*) FROM heavy_queue").getInt() == 1);
}

TEST_CASE("maintenance: database checkpoints and vacuums a mostly empty file", "[store]") {
    Fixture f;
    REQUIRE(f.db.exec("CREATE TABLE junk (b BLOB)"));
    REQUIRE(
        f.db.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 500)"
                  " INSERT INTO junk SELECT randomblob(4096) FROM n"));
    REQUIRE(f.db.exec("DROP TABLE junk"));
    CHECK(f.maintenance.database().value() == "checkpointed, optimized, vacuumed");
    CHECK(f.maintenance.database().value() == "checkpointed, optimized");
}

TEST_CASE("maintenance: an unreadable repo is not a deleted one", "[store]") {
    if (::geteuid() == 0) {
        SKIP("root reads through mode 000");
    }
    Fixture f;
    const fs::path locked = f.dir.path() / "locked";
    const auto repo = make_repo(locked / "repo");
    f.session_in(repo);
    fs::permissions(locked, fs::perms::none);
    auto swept = f.maintenance.sessions();
    fs::permissions(locked, fs::perms::owner_all);
    REQUIRE(swept);
    CHECK(*swept == "pruned 0 sessions, dropped 0 of deleted dirs");
    CHECK(sessions::latest(f.db, repo.string()).value().size() == 1);
}

TEST_CASE("maintenance: scratch never follows a tmp/ symlink out of the repo", "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    f.session_in(repo);
    const fs::path outside = f.dir.path() / "outside";
    write_file(outside / "lol" / "old.txt", "x");
    set_mtime(outside / "lol" / "old.txt", f.clock.at() - std::chrono::days(30));
    fs::create_directory_symlink(outside, repo / "tmp");

    CHECK(f.maintenance.scratch().value() == "removed 0 scratch files");
    CHECK(fs::exists(outside / "lol" / "old.txt"));
}

TEST_CASE("maintenance: a spill a live session names outlives the 7-day sweep", "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    const fs::path out = repo / "tmp" / "lol" / "out";
    const auto live = f.session_in(repo);
    const auto child =
        sessions::create(f.db,
                         {.parent_id = live, .cwd = repo.string(), .repo_root = repo.string()},
                         f.clock.at())
            .value()
            .id;
    const auto ended = f.session_in(repo);
    const auto named = [&](const fs::path& p) {
        return std::format(R"({{"role":"tool","content":"[saved to {}]"}})", p.string());
    };
    REQUIRE(messages::append(
        f.db, live, {.role = "tool", .content_json = named(out / "main-1.txt")}, f.clock.at()));
    REQUIRE(messages::append(
        f.db, child, {.role = "tool", .content_json = named(out / "w-2.txt")}, f.clock.at()));
    REQUIRE(messages::append(
        f.db, ended, {.role = "tool", .content_json = named(out / "old-3.txt")}, f.clock.at()));
    for (const auto* name : {"main-1.txt", "w-2.txt", "old-3.txt", "main-1.txt.bak"}) {
        write_file(out / name, "x");
        set_mtime(out / name, f.clock.at() - std::chrono::days(9));
    }
    const auto window = SessionLock::acquire(f.paths.locks(), live).value();

    CHECK(f.maintenance.scratch().value() == "removed 2 scratch files");
    CHECK(fs::exists(out / "main-1.txt"));
    CHECK(fs::exists(out / "w-2.txt"));         // its subagent's
    CHECK_FALSE(fs::exists(out / "old-3.txt")); // no lol holds that session
    CHECK_FALSE(fs::exists(out / "main-1.txt.bak"));
}

TEST_CASE("maintenance: a checkout whose path has a space keeps its named spills", "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "my repo");
    const fs::path out = repo / "tmp" / "lol" / "out";
    const auto live = f.session_in(repo);
    REQUIRE(messages::append(
        f.db,
        live,
        {.role = "tool",
         .content_json = std::format(R"({{"role":"tool","content":"[saved to {}]"}})",
                                     (out / "main-1.txt").string())},
        f.clock.at()));
    for (const auto* name : {"main-1.txt", "other.txt"}) {
        write_file(out / name, "x");
        set_mtime(out / name, f.clock.at() - std::chrono::days(9));
    }
    const auto window = SessionLock::acquire(f.paths.locks(), live).value();
    CHECK(f.maintenance.scratch().value() == "removed 1 scratch files");
    CHECK(fs::exists(out / "main-1.txt"));
    CHECK_FALSE(fs::exists(out / "other.txt"));
}

TEST_CASE("maintenance: a stop as the VACUUM starts keeps it from running", "[store][slow]") {
    Fixture f;
    REQUIRE(f.db.exec("CREATE TABLE junk (b BLOB)"));
    REQUIRE(
        f.db.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 2000)"
                  " INSERT INTO junk SELECT randomblob(4096) FROM n"));
    REQUIRE(f.db.exec("DROP TABLE junk"));
    std::stop_source stop;
    sqlite3_trace_v2(
        f.db.raw().getHandle(),
        SQLITE_TRACE_STMT,
        [](unsigned, void* context, void* statement, void*) -> int {
            const char* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
            if (sql != nullptr && std::string_view{sql} == "VACUUM") {
                static_cast<std::stop_source*>(context)->request_stop();
            }
            return 0;
        },
        &stop);
    const auto report = f.maintenance.run(stop.get_token());
    sqlite3_trace_v2(f.db.raw().getHandle(), 0, nullptr, nullptr);
    REQUIRE_FALSE(report.empty());
    const auto& last = report.back();
    CHECK(last.job == "database");
    const auto code = last.error.transform([](const Error& e) { return e.code; });
    CHECK(code == std::optional{Code::interrupted});
    CHECK(f.db.raw().execAndGet("PRAGMA freelist_count").getInt64() > 1000); // not vacuumed
}

TEST_CASE("maintenance: retention keeps an unfinished judged run of the last 14 days", "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    const auto run = f.session_in(repo);
    REQUIRE(sessions::set_run(f.db, run, R"({"run":{"goal":"g","judged":true}})"));
    for (int i = 0; i < 5; ++i) {
        f.clock.advance(std::chrono::seconds(1));
        (void)f.session_in(repo);
    }
    REQUIRE(f.maintenance.sessions());
    CHECK(sessions::get(f.db, run));
    // Untouched for 15 days, it is one unfinished run among others again: four newer ones (that
    // no judge holds) push it out.
    f.clock.advance(std::chrono::days(15));
    for (int i = 0; i < 4; ++i) {
        f.clock.advance(std::chrono::seconds(1));
        const auto newer = f.session_in(repo);
        REQUIRE(sessions::set_run(f.db, newer, R"({"run":{"goal":"chat","judged":false}})"));
    }
    REQUIRE(f.maintenance.sessions());
    CHECK(sessions::get(f.db, run).error().code == Code::not_found);
}

TEST_CASE("maintenance: unclaim gives back only the day's run this object won", "[store]") {
    Fixture f;
    CHECK_FALSE(f.maintenance.unclaim().value()); // nothing claimed
    REQUIRE(f.maintenance.claim().value());
    Maintenance other(f.db, f.paths, f.clock.now());
    CHECK_FALSE(other.claim().value());
    CHECK_FALSE(other.unclaim().value()); // it never won
    CHECK(f.maintenance.unclaim().value());
    CHECK(other.claim().value()); // the next start runs it
    CHECK_FALSE(f.maintenance.unclaim().value());

    // A stamp moved by another process since is left alone.
    f.clock.advance(std::chrono::hours(25));
    REQUIRE(f.maintenance.claim().value());
    REQUIRE(kv::set(f.db, "maintenance_at", "123"));
    CHECK_FALSE(f.maintenance.unclaim().value());
    CHECK(kv::get(f.db, "maintenance_at").value() == "123");
}

TEST_CASE("maintenance: a stop before a job ends the run there", "[store]") {
    Fixture f;
    std::stop_source stop;
    stop.request_stop();
    CHECK(f.maintenance.run(stop.get_token()).empty());
}

TEST_CASE("maintenance: a stop interrupts a running VACUUM at once, and lol.db is whole",
          "[store][slow]") {
    Fixture f;
    // ~48 MiB kept and as much freed: a VACUUM that rewrites 48 MiB takes far longer than the
    // stop below waits.
    REQUIRE(f.db.exec("CREATE TABLE kept (b BLOB); CREATE TABLE junk (b BLOB)"));
    for (const auto* table : {"kept", "junk"}) {
        REQUIRE(f.db.exec(std::format(
            "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 12000)"
            " INSERT INTO {} SELECT randomblob(4096) FROM n",
            table)));
    }
    REQUIRE(f.db.exec("DROP TABLE junk"));

    std::stop_source stop;
    std::atomic<std::chrono::steady_clock::time_point::rep> asked{0};
    std::jthread stopper;

    // The trace hook sees the VACUUM start; a thread asks to stop 20 ms into it.
    struct Hook {
        std::stop_source* stop;
        std::atomic<std::chrono::steady_clock::time_point::rep>* asked;
        std::jthread* stopper;
    } hook{&stop, &asked, &stopper};

    sqlite3_trace_v2(
        f.db.raw().getHandle(),
        SQLITE_TRACE_STMT,
        [](unsigned, void* context, void* statement, void*) -> int {
            auto* h = static_cast<Hook*>(context);
            const char* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
            if (sql != nullptr && std::string_view{sql} == "VACUUM" && !h->stopper->joinable()) {
                *h->stopper = std::jthread([h] {
                    std::this_thread::sleep_for(std::chrono::milliseconds{20});
                    h->asked->store(std::chrono::steady_clock::now().time_since_epoch().count());
                    h->stop->request_stop();
                });
            }
            return 0;
        },
        &hook);
    const auto report = f.maintenance.run(stop.get_token());
    const auto returned = std::chrono::steady_clock::now();
    stopper.join();
    sqlite3_trace_v2(f.db.raw().getHandle(), 0, nullptr, nullptr);

    REQUIRE(asked.load() != 0);
    const auto took = returned - std::chrono::steady_clock::time_point{
                                     std::chrono::steady_clock::duration{asked.load()}};
    CHECK(took < std::chrono::seconds{1}); // generous: a shared box, sanitizers
    REQUIRE_FALSE(report.empty());
    const auto& last = report.back();
    CHECK(last.job == "database");
    const auto* error = last.error ? &*last.error : nullptr;
    REQUIRE(error != nullptr);
    CHECK(error->code == Code::interrupted);
    CHECK(f.db.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
    CHECK(f.db.raw().execAndGet("SELECT COUNT(*) FROM kept").getInt() == 12000);
}
