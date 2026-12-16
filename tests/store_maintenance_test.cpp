#include "lol/store/heavy.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/sessions.hpp"

#include "support/store_fakes.hpp"
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <format>

using namespace lol::store;
using lol::store::test::FakeClock;
using lol::store::test::git;
using lol::store::test::make_repo;
using lol::store::test::set_mtime;
using lol::store::test::TempDir;
using lol::store::test::write_file;

namespace fs = std::filesystem;

namespace {

// Undo's records (contracts § 12): of a file that existed, with a copy beside it, and of a new one.
constexpr std::string_view kChanged =
    R"({"agent":"main","step":"1.1","path":"/r/a","mode":420,"after":"00000000000000aa"})";
constexpr std::string_view kCreated = R"({"agent":"main","step":"1.1","path":"/r/new"})";

struct Fixture {
    TempDir dir;
    FakeClock clock;
    Paths paths = lol::store::test::paths_of(dir);
    Db db = Db::open(paths.db()).value();
    Maintenance maintenance{db, paths, clock.now()};

    std::int64_t session_in(const fs::path& repo) {
        return sessions::create(db, {.cwd = repo.string(), .repo_root = repo.string()}, clock.at())
            .value()
            .id;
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
            std::format("INSERT INTO sessions (cwd, repo_root, scope, created_at, updated_at)"
                        " VALUES ('{0}', '{0}', '{0}', {1}, {1})",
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

TEST_CASE("maintenance: snapshots of deleted sessions go, live ones stay", "[store]") {
    Fixture f;
    const auto live = f.session_in(make_repo(f.dir.path() / "repo"));
    const auto root = f.paths.snapshots();
    const auto kept = root / std::to_string(live);
    const auto gone = root / std::to_string(live + 100);
    const auto backup = root / (std::to_string(live + 100) + ".bak"); // no session's name
    for (const auto& dir : {kept, gone, backup}) {
        write_file(dir / "1", "old bytes");
        write_file(dir / "1.json", kChanged);
        write_file(dir / "2.json", kCreated);
    }
    for (int pass = 0; pass < 2; ++pass) {
        REQUIRE(f.maintenance.snapshots());
        CHECK(fs::exists(kept / "1"));
        CHECK(fs::exists(backup / "1"));
        CHECK_FALSE(fs::exists(gone));
    }
}

TEST_CASE("maintenance: whatever undo did not write in a deleted session's directory stays",
          "[store]") {
    Fixture f;
    const auto dir = f.paths.snapshots() / "900";
    const auto elsewhere = f.dir.path() / "elsewhere";
    write_file(elsewhere / "precious", "theirs");
    write_file(dir / "1", "old bytes");
    write_file(dir / "1.json", kChanged);
    write_file(dir / "2", "theirs"); // its record is of a file that was new: undo made no copy
    write_file(dir / "2.json", kCreated);
    write_file(dir / "3.json", kChanged); // the user put a link where its copy was
    fs::create_symlink(elsewhere / "precious", dir / "3");
    write_file(dir / "7", "theirs"); // named like a copy, in no record
    write_file(dir / "notes.txt", "theirs");
    write_file(dir / "8" / "deep", "theirs");
    fs::create_directory_symlink(elsewhere, dir / "link");

    for (int pass = 0; pass < 2; ++pass) {
        REQUIRE(f.maintenance.snapshots());
        for (const auto* left : {"2", "3", "7", "notes.txt", "8/deep", "link/precious"}) {
            INFO(left);
            CHECK(fs::exists(dir / left));
        }
        CHECK_FALSE(fs::exists(dir / "1"));
        CHECK_FALSE(fs::exists(dir / "1.json"));
    }
}

TEST_CASE("maintenance: a directory with a record nobody can read is left alone", "[store]") {
    Fixture f;
    const auto dir = f.paths.snapshots() / "900";
    write_file(dir / "1", "old bytes");
    write_file(dir / "1.json", kChanged);
    bool theirs = false; // the user also has a file where that record's copy would be
    SECTION("damaged") {
        write_file(dir / "2.json", "{\"agent\":\"main\",");
    }
    SECTION("the user's own") {
        write_file(dir / "2.json", "{\"mine\":1}");
    }
    SECTION("undo's keys with other values") {
        write_file(dir / "2.json",
                   GENERATE(R"({"agent":"main","step":"1.1","path":"/r/a","mode":null})",
                            R"({"agent":null,"step":null,"path":null,"mode":null})",
                            R"({"agent":"main","step":"1.1","path":"notes","mode":420})",
                            R"({"agent":"main","step":"1.1","path":"/r/a","mode":420,"mine":1})"));
        write_file(dir / "2", "theirs");
        theirs = true;
    }
    SECTION("too large to be one") {
        write_file(dir / "2.json",
                   std::format(R"({{"agent":"main","step":"1.1","path":"/{}","mode":420}})",
                               std::string(70'000, 'a')));
        write_file(dir / "2", "theirs");
        theirs = true;
    }
    SECTION("a link") {
        fs::create_symlink(dir / "1.json", dir / "2.json");
    }
    REQUIRE(f.maintenance.snapshots());
    for (const auto* left : {"1", "1.json", "2.json"}) {
        CHECK(fs::exists(dir / left));
    }
    CHECK(fs::exists(dir / "2") == theirs);
}

TEST_CASE("maintenance: a link with a deleted session's name is not followed", "[store]") {
    Fixture f;
    const auto elsewhere = f.dir.path() / "elsewhere";
    write_file(elsewhere / "1", "old bytes");
    write_file(elsewhere / "1.json", kChanged);
    fs::create_directories(f.paths.snapshots());
    fs::create_directory_symlink(elsewhere, f.paths.snapshots() / "900");
    REQUIRE(f.maintenance.snapshots());
    CHECK(fs::exists(elsewhere / "1"));
    CHECK(fs::exists(elsewhere / "1.json"));
    CHECK(fs::is_symlink(f.paths.snapshots() / "900"));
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
