#include "lol/config/scratchpad.hpp"
#include "lol/os/fd.hpp"
#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/places.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"

#include "support/mount_ids.hpp"
#include "support/mounts.hpp"
#include "support/store_fakes.hpp"
#include <fcntl.h>
#include <sqlite3.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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

    Fixture() { clock.past_the_files(std::chrono::days(30)); }

    std::int64_t session_in(const fs::path& repo) {
        const auto id =
            sessions::create(db, {.cwd = repo.string(), .repo_root = repo.string()}, clock.at())
                .value()
                .id;
        REQUIRE(messages::append(db, id, {.role = "user", .content_json = "{}"}, clock.at()));
        return id;
    }
};

// 2 MB of pages that nothing uses any more.
void fill_and_free(Db& db) {
    REQUIRE(db.exec("CREATE TABLE junk (b BLOB)"));
    REQUIRE(db.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 500)"
                    " INSERT INTO junk SELECT randomblob(4096) FROM n"));
    REQUIRE(db.exec("DROP TABLE junk"));
}

// As a lol before v1.21 made its lol.db: nothing of it goes back to the disk without a VACUUM.
void as_an_older_lol_made_it(Db& db) {
    REQUIRE(db.exec("PRAGMA auto_vacuum = NONE"));
    REQUIRE(db.exec("VACUUM"));
    REQUIRE(db.raw().execAndGet("PRAGMA auto_vacuum").getInt() == 0);
}

// Another lol that has a session open.
class OpenWindow {
public:
    OpenWindow(const Paths& paths, std::int64_t id) {
        REQUIRE(::pipe(ready_.data()) == 0);
        window_.emplace([&, id] {
            auto lock = SessionLock::acquire(paths.locks(), id);
            const char byte = lock ? 'y' : 'n';
            [[maybe_unused]] const auto sent = ::write(ready_[1], &byte, 1);
            for (;;) {
                ::pause();
            }
            return 0;
        });
        char byte = 0;
        REQUIRE(::read(ready_[0], &byte, 1) == 1);
        ::close(ready_[0]);
        ::close(ready_[1]);
        REQUIRE(byte == 'y');
    }

private:
    std::array<int, 2> ready_{};
    std::optional<lol::store::test::Child> window_;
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

TEST_CASE("maintenance: what goes last in line walks directories and never writes lol.db",
          "[store]") {
    // Seen: a nice-19 thread parked inside a write kept a run's own saves waiting for 0.3 s and
    // more on a loaded box.
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    f.session_in(repo);
    const fs::path old = repo / "tmp" / "lol" / "old.log";
    write_file(old, "x");
    set_mtime(old, f.clock.at() - std::chrono::days(30));

    struct Seen {
        bool quiet = false;
        int jobs = 0;
        int commits = 0;
        int quiet_commits = 0;
    } seen;

    sqlite3_commit_hook( // of a transaction that wrote
        f.db.raw().getHandle(),
        [](void* to) {
            auto& s = *static_cast<Seen*>(to);
            ++(s.quiet ? s.quiet_commits : s.commits);
            return 0;
        },
        &seen);
    bool swept_quietly = false;
    const auto report = f.maintenance.run({}, [&](const std::function<void()>& job) {
        seen.quiet = true;
        const bool there = fs::exists(old);
        job();
        swept_quietly = swept_quietly || (there && !fs::exists(old));
        seen.quiet = false;
        ++seen.jobs;
    });
    sqlite3_commit_hook(f.db.raw().getHandle(), nullptr, nullptr);
    CHECK(report.size() == 5);
    CHECK(swept_quietly);
    CHECK(seen.jobs == 2);
    CHECK(seen.commits > 0);
    CHECK(seen.quiet_commits == 0);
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
    f.clock.advance(std::chrono::days(31)); // gone for good only after 30 days unused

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
    f.clock.advance(std::chrono::days(31)); // gone for good only after 30 days unused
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
    fs::create_directories(scratch / "left" / "empty");
    set_mtime(scratch / "left" / "empty", old);
    fs::create_directories(scratch / "at-work" / "empty"); // a running lol writes into it next
    set_mtime(scratch / "at-work" / "empty", fresh);

    auto done = f.maintenance.scratch();
    REQUIRE(done);
    CHECK(*done == "removed 3 scratch files");
    CHECK_FALSE(fs::exists(scratch / "out" / "old.log"));
    CHECK(fs::exists(scratch / "out" / "new.log"));
    CHECK_FALSE(fs::exists(scratch / "clones")); // emptied dirs go too
    CHECK_FALSE(fs::exists(scratch / "left"));
    CHECK(fs::exists(scratch / "at-work" / "empty"));
    CHECK(fs::exists(scratch / "kept" / "theirs.txt"));
    CHECK(fs::exists(repo / "tmp" / "keep-me.txt"));
    CHECK(fs::exists(repo / "src" / "old-source.cpp"));
    CHECK(fs::exists(f.dir.path() / "outside" / "old.txt"));
    CHECK(fs::is_symlink(scratch / "escape"));
    CHECK_FALSE(fs::exists(f.paths.cache / "abc" / "old.bin"));
    CHECK(f.maintenance.scratch().value() == "removed 0 scratch files");
}

TEST_CASE("maintenance: what was unpacked into scratch is as old as that, not as its times say",
          "[store]") {
    // Failure first: a source tree of last year, unpacked an hour ago, was gone at the next start.
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    f.session_in(repo);
    const fs::path tree = repo / "tmp" / "lol" / "lib-1.2";
    write_file(tree / "src" / "main.c", "x");
    fs::create_directories(tree / "empty");
    f.clock.past_the_files(std::chrono::days(1));
    for (const fs::path& p : {tree / "src" / "main.c", tree / "src", tree / "empty", tree}) {
        set_mtime(p, f.clock.at() - std::chrono::days(400));
    }
    CHECK(f.maintenance.scratch().value() == "removed 0 scratch files");
    CHECK(fs::exists(tree / "src" / "main.c"));
    CHECK(fs::exists(tree / "empty"));

    f.clock.past_the_files(std::chrono::days(8)); // and a week later it is old
    CHECK(f.maintenance.scratch().value() == "removed 1 scratch files");
    CHECK_FALSE(fs::exists(tree));
}

TEST_CASE("maintenance: scratch leaves what is mounted into it alone", "[store]") {
    if (!lol::test::kernel_gives_mount_ids()) {
        SKIP("this kernel gives no mount ids: scratch is swept only at its top");
    }
    const TempDir dir;
    const auto paths = lol::store::test::paths_of(dir);
    const auto mine = dir.path() / "mine";
    write_file(mine / "old.txt", "x");
    write_file(paths.cache / "abc" / "old.bin", "x");
    fs::create_directories(paths.cache / "data");
    FakeClock clock;
    clock.past_the_files(std::chrono::days(30));
    for (const fs::path& p : {mine / "old.txt", paths.cache / "abc" / "old.bin"}) {
        set_mtime(p, clock.at() - std::chrono::days(8));
    }
    const auto ran = lol::test::with_bind_mount(mine, paths.cache / "data", [&] {
        Db db = Db::open(paths.db()).value();
        Maintenance maintenance{db, paths, clock.now()};
        const auto done = maintenance.scratch();
        return done && *done == "removed 1 scratch files" ? 0 : 1;
    });
    if (!ran) {
        SKIP("the kernel refuses an unprivileged user and mount namespace or a bind mount in it");
    }
    CHECK(*ran == 0);
    CHECK(fs::exists(mine / "old.txt"));
    CHECK_FALSE(fs::exists(paths.cache / "abc" / "old.bin"));
}

namespace {

// A pad as Scratchpad::open names one: `<home hash>-<session>-XXXXXX`.
fs::path pad_of(const Fixture& f, std::int64_t id, const fs::path& lol_dir = {}) {
    return f.paths.scratchpads /
           (lol::config::scratchpad_name(id, lol_dir.empty() ? f.paths.lol_dir() : lol_dir) +
            "-abc123");
}

void make_root(const Fixture& f) {
    fs::create_directories(f.paths.scratchpads);
    // Its $TMPDIR closed to others too, whatever the umask: Scratchpad::open refuses one others
    // can write that is not sticky.
    fs::permissions(f.paths.scratchpads.parent_path().parent_path(), fs::perms::owner_all);
    fs::permissions(f.paths.scratchpads.parent_path(), fs::perms::owner_all);
    fs::permissions(f.paths.scratchpads, fs::perms::owner_all);
}

} // namespace

TEST_CASE("maintenance: a scratchpad under a symlinked lol-<uid> is never swept", "[store]") {
    Fixture f;
    const fs::path root = f.paths.scratchpads;
    const auto theirs = f.dir.path() / "theirs";
    // Named as this home's: only the symlink check keeps it.
    const auto pad = theirs / "scratchpad" / pad_of(f, 12).filename();
    write_file(pad / "x.py", "print(1)");
    fs::permissions(theirs, fs::perms::owner_all);
    fs::permissions(theirs / "scratchpad", fs::perms::owner_all);
    fs::create_directories(root.parent_path().parent_path());
    fs::create_directory_symlink(theirs, root.parent_path());
    set_mtime(pad, f.clock.at() - std::chrono::days(3));
    CHECK(f.maintenance.scratchpads().value() == "removed 0 scratchpads");
    CHECK(fs::exists(pad / "x.py"));
}

TEST_CASE("maintenance: an orphaned scratchpad goes after a day, a live session's stays",
          "[store]") {
    if (!lol::test::kernel_gives_mount_ids()) {
        SKIP("no mount id from statx before Linux 5.8: pads stay whole (config_scratchpad_test)");
    }
    Fixture f;
    make_root(f);
    const fs::path root = f.paths.scratchpads;
    const auto old = f.clock.at() - std::chrono::days(2);
    const auto pad = [&](std::int64_t id) { return pad_of(f, id); };
    // 1: killed -9 two days ago; 2: open in a lol right now; 3: an hour old; another home's
    // session 1; a dir lol never makes.
    const auto theirs = pad_of(f, 1, f.dir.path() / "other" / ".lol");
    write_file(f.dir.path() / "outside" / "keep.txt", "mine");
    write_file(pad(1) / "x.py", "print(1)");
    fs::create_directory_symlink(f.dir.path() / "outside", pad(1) / "link");
    write_file(pad(2) / "y.py", "print(2)");
    write_file(pad(3) / "z.py", "print(3)");
    write_file(theirs / "t.py", "print(4)");
    write_file(root / "notes" / "n.txt", "n");
    for (const fs::path& dir : {pad(1), pad(2), theirs, root / "notes"}) {
        set_mtime(dir, old);
    }
    set_mtime(pad(3), f.clock.at() - std::chrono::hours(1));
    const auto live = SessionLock::acquire(f.paths.locks(), 2);
    REQUIRE(live);

    CHECK(f.maintenance.scratchpads().value() == "removed 1 scratchpads");
    CHECK_FALSE(fs::exists(pad(1)));
    CHECK(fs::exists(f.dir.path() / "outside" / "keep.txt")); // the link was not followed
    CHECK(fs::exists(pad(2) / "y.py"));
    CHECK(fs::exists(pad(3) / "z.py"));
    CHECK(fs::exists(theirs / "t.py"));
    CHECK(fs::exists(root / "notes" / "n.txt"));
}

TEST_CASE("maintenance: a resume while the sweep runs gets its own pad, which survives it",
          "[store]") {
    if (!lol::test::kernel_gives_mount_ids()) {
        SKIP("no mount id from statx before Linux 5.8: pads stay whole (config_scratchpad_test)");
    }
    Fixture f;
    make_root(f);
    write_file(pad_of(f, 12) / "old.py", "print(1)");
    set_mtime(pad_of(f, 12), f.clock.at() - std::chrono::days(2));
    // The sweep reads the clock once it holds the root, before it picks: the resume lands there.
    std::optional<lol::config::Scratchpad> resumed;
    fs::path resumed_at;
    Maintenance sweep(f.db, f.paths, [&] {
        if (!resumed) {
            auto pad = lol::config::Scratchpad::open(
                f.paths.scratchpads, lol::config::scratchpad_name(12, f.paths.lol_dir()));
            REQUIRE(pad);
            resumed_at = pad->path();
            write_file(resumed_at / "new.py", "print(2)");
            set_mtime(resumed_at, f.clock.at());
            resumed.emplace(std::move(*pad));
        }
        return f.clock.at();
    });
    CHECK(sweep.scratchpads().value() == "removed 1 scratchpads");
    CHECK_FALSE(fs::exists(pad_of(f, 12)));
    REQUIRE_FALSE(resumed_at.empty());
    CHECK(resumed_at != pad_of(f, 12));
    CHECK(fs::exists(resumed_at / "new.py"));
}

TEST_CASE("maintenance: a deep orphaned scratchpad goes whole; what it cannot take is named",
          "[store]") {
    if (!lol::test::kernel_gives_mount_ids()) {
        SKIP("no mount id from statx before Linux 5.8: pads stay whole (config_scratchpad_test)");
    }
    Fixture f;
    make_root(f);
    // `file` under that many directories: made and looked for one by one, as 520 are a longer path
    // than macOS takes.
    const auto nested = [](const fs::path& top, int levels, const char* file, int flags) {
        fs::create_directories(top);
        lol::os::Fd at{::open(top.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        for (int i = 0; i < levels; ++i) {
            if ((flags & O_CREAT) != 0) {
                (void)::mkdirat(at.get(), "d", 0755);
            }
            at = lol::os::Fd{::openat(at.get(), "d", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        }
        return static_cast<bool>(lol::os::Fd{::openat(at.get(), file, flags | O_CLOEXEC, 0644)});
    };
    const auto deep = pad_of(f, 4);
    const auto deeper =
        f.paths.scratchpads / (lol::config::scratchpad_name(5, f.paths.lol_dir()) + "-xyz789");
    REQUIRE(nested(deep, 100, "x.txt", O_CREAT | O_WRONLY));   // past the exit's 16 levels
    REQUIRE(nested(deeper, 520, "y.txt", O_CREAT | O_WRONLY)); // past the sweep's 512
    for (const fs::path& dir : {deep, deeper}) {
        set_mtime(dir, f.clock.at() - std::chrono::days(2));
    }
    const auto said = f.maintenance.scratchpads().value();
    CHECK_FALSE(fs::exists(deep));
    CHECK(nested(deeper, 520, "y.txt", O_RDONLY));
    CHECK(
        said.starts_with("removed 1 scratchpads; scratchpad " + deeper.filename().string() + ": "));
    CHECK(said.ends_with(" entries left"));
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

TEST_CASE("maintenance: an older lol's mostly empty file is rewritten once, then shrinks in steps",
          "[store]") {
    Fixture f;
    as_an_older_lol_made_it(f.db);
    Maintenance small{f.db, f.paths, f.clock.now(), 0}; // any size: the file here is 2 MiB
    fill_and_free(f.db);
    CHECK(small.database().value() == "checkpointed, vacuumed");
    CHECK(small.database().value() == "checkpointed");
    fill_and_free(f.db);
    CHECK(small.database().value() == "checkpointed, gave back 2 MB");
}

TEST_CASE("maintenance: a stop between two steps keeps what went back, and the rest for later",
          "[store]") {
    Fixture f;
    fill_and_free(f.db);
    std::stop_source stop;
    sqlite3_trace_v2(
        f.db.raw().getHandle(),
        SQLITE_TRACE_PROFILE, // as a statement ends
        [](unsigned, void* context, void* statement, void*) -> int {
            const char* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
            if (sql != nullptr && std::string_view{sql}.starts_with("PRAGMA incremental_vacuum")) {
                static_cast<std::stop_source*>(context)->request_stop();
            }
            return 0;
        },
        &stop);
    Maintenance small{f.db, f.paths, f.clock.now(), 0};
    const auto report = small.run(stop.get_token());
    sqlite3_trace_v2(f.db.raw().getHandle(), 0, nullptr, nullptr);
    REQUIRE_FALSE(report.empty());
    CHECK(report.back().job == "database");
    CHECK(report.back().error.transform([](const Error& e) { return e.code; }) ==
          std::optional{Code::interrupted});
    const auto left = f.db.raw().execAndGet("PRAGMA freelist_count").getInt64();
    CHECK(left > 100);
    CHECK(left < 400); // one step went back
    CHECK(small.run().back().summary.starts_with("checkpointed, gave back"));
    CHECK(f.db.raw().execAndGet("PRAGMA freelist_count").getInt64() == 0);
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

TEST_CASE("maintenance: who is open cannot be read: no scratch file goes, and it says so",
          "[store]") {
    if (::geteuid() == 0) {
        SKIP("root reads through mode 000");
    }
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    f.session_in(repo);
    const fs::path old = repo / "tmp" / "lol" / "out" / "main-1.txt";
    write_file(old, "x");
    set_mtime(old, f.clock.at() - std::chrono::days(9));
    fs::create_directories(f.paths.locks());
    fs::permissions(f.paths.locks(), fs::perms::none);
    const auto swept = f.maintenance.scratch();
    fs::permissions(f.paths.locks(), fs::perms::owner_all);
    REQUIRE_FALSE(swept);
    CHECK(swept.error().message.contains("cannot read"));
    CHECK(fs::exists(old)); // an open session might name it
}

TEST_CASE("maintenance: a scratch file an open session names from its checkout stays", "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    const auto other = make_repo(f.dir.path() / "other");
    f.session_in(other);
    const auto live = f.session_in(repo);
    const auto says = [&](std::string_view text) {
        REQUIRE(messages::append(
            f.db,
            live,
            {.role = "assistant", .content_json = std::format(R"({{"text":"{}"}})", text)},
            f.clock.at()));
    };
    says("cat ./tmp/lol/plan.md|head -3 && wc -l tmp/lol/out/a.log");
    says("What is left is in tmp/lol/left.txt.");
    // A name may hold what ends one elsewhere.
    says("see tmp/lol/build:debug.log, tmp/lol/a|b&c.txt: (tmp/lol/out(1).txt).");
    says(R"(cat 'tmp/lol/my notes.txt' \"tmp/lol/two words.md\" tmp/lol/the\\ last\\ one.md\nls)");
    // However many of them it holds.
    const auto blanks = std::string(40, ' ');
    says(std::format(R"(cat 'tmp/lol/a{}.txt' \"tmp/lol/b{}.txt\")", blanks, blanks));
    std::string escaped;
    for (int i = 0; i < 40; ++i) {
        escaped += R"(\\ )";
    }
    says(std::format("cat tmp/lol/c{}.txt", escaped));
    says(R"(cat 'tmp/lol/build\\debug.log' 'tmp/lol/say \"hi\" twice.txt')");
    // Nor do quotes end one that stands in the other kind, or behind a backslash.
    says(std::format(R"(cat \"tmp/lol/d{}'s.txt\" 'tmp/lol/e{}\"s.txt')", blanks, blanks));
    says(R"(cat 'tmp/lol/it'\\''s.txt' tmp/lol/\"my own\".txt tmp/lol/one\\ \\(1\\).txt)");
    says(R"(cat tmp/lol/\"it's\"\\ two.txt \"tmp/lol/it's\"\\ three.txt)");
    says(R"(cat \"$PWD/tmp/lol\"/five.txt)");
    std::vector<std::string> kept{R"(build\debug.log)",
                                  "d" + blanks + "'s.txt",
                                  "e" + blanks + "\"s.txt",
                                  "it's.txt",
                                  "it's two.txt",
                                  "it's three.txt",
                                  "five.txt",
                                  "my own.txt",
                                  "one (1).txt",
                                  R"(say "hi" twice.txt)",
                                  "my notes.txt",
                                  "two words.md",
                                  "the last one.md",
                                  "a" + blanks + ".txt",
                                  "b" + blanks + ".txt",
                                  "c" + blanks + ".txt",
                                  "plan.md",
                                  "out/a.log",
                                  "left.txt",
                                  "build:debug.log",
                                  "a|b&c.txt",
                                  "out(1).txt"};
    write_file(repo / "tmp" / "lol" / "unnamed.txt", "x");
    for (const auto& name : kept) {
        write_file(repo / "tmp" / "lol" / name, "x");
    }
    write_file(other / "tmp" / "lol" / "plan.md", "x"); // of another checkout: nobody names it
    const auto window = SessionLock::acquire(f.paths.locks(), live).value();
    CHECK(f.maintenance.scratch().value() == "removed 2 scratch files");
    for (const auto& name : kept) {
        INFO(name);
        CHECK(fs::exists(repo / "tmp" / "lol" / name));
    }
    CHECK_FALSE(fs::exists(other / "tmp" / "lol" / "plan.md"));
}

TEST_CASE("maintenance: a scratch file written while the sweep reads the messages stays",
          "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    const auto window = SessionLock::acquire(f.paths.locks(), f.session_in(repo)).value();

    struct Written {
        fs::path file;
        TimePoint at;
    } log{.file = repo / "tmp" / "lol" / "build.log", .at = f.clock.at()};

    write_file(log.file, "x");
    write_file(repo / "tmp" / "lol" / "old.log", "x");
    sqlite3_trace_v2(
        f.db.raw().getHandle(),
        SQLITE_TRACE_STMT,
        [](unsigned, void* context, void* statement, void*) -> int {
            const char* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
            if (sql != nullptr && std::string_view{sql}.starts_with("WITH RECURSIVE tree")) {
                const auto& now = *static_cast<Written*>(context);
                set_mtime(now.file, now.at);
            }
            return 0;
        },
        &log);
    CHECK(f.maintenance.scratch().value() == "removed 1 scratch files");
    sqlite3_trace_v2(f.db.raw().getHandle(), 0, nullptr, nullptr);
    CHECK(fs::exists(log.file));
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

TEST_CASE("maintenance: a stop as the VACUUM starts keeps it from running", "[store]") {
    Fixture f;
    as_an_older_lol_made_it(f.db);
    fill_and_free(f.db);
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
    Maintenance small{f.db, f.paths, f.clock.now(), 0}; // the file here is 2 MiB
    const auto report = small.run(stop.get_token());
    sqlite3_trace_v2(f.db.raw().getHandle(), 0, nullptr, nullptr);
    REQUIRE_FALSE(report.empty());
    const auto& last = report.back();
    CHECK(last.job == "database");
    const auto code = last.error.transform([](const Error& e) { return e.code; });
    CHECK(code == std::optional{Code::interrupted});
    CHECK(f.db.raw().execAndGet("PRAGMA freelist_count").getInt64() > 450); // not vacuumed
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
          "[store]") {
    // Proves: a stop from another thread while the VACUUM copies its tables ends it at that copy,
    // and lol.db is what it was. Placed by a step of the VACUUM, not by a clock, so the file can be
    // small.
    Fixture f;
    as_an_older_lol_made_it(f.db);
    REQUIRE(f.db.exec("CREATE TABLE kept (b BLOB); CREATE TABLE junk (b BLOB)"));
    for (const auto* table : {"kept", "junk"}) {
        REQUIRE(f.db.exec(std::format(
            "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1000)"
            " INSERT INTO {} SELECT randomblob(4096) FROM n",
            table)));
    }
    REQUIRE(f.db.exec("DROP TABLE junk"));

    // A VACUUM copies each table with SQL of its own (`INSERT INTO vacuum_….'kept' SELECT …`),
    // which SQLite does not trace but asks the authorizer about.
    struct Hook {
        std::stop_source stop;
        bool asked = false;
        int went_on = 0; // copies the VACUUM still began after the stop
    } hook;

    sqlite3_set_authorizer(
        f.db.raw().getHandle(),
        [](void* context, int action, const char* table, const char*, const char* db, const char*) {
            auto* h = static_cast<Hook*>(context);
            if (action != SQLITE_INSERT || !std::string_view{db}.starts_with("vacuum_")) {
                return SQLITE_OK;
            }
            if (h->asked) {
                ++h->went_on;
            } else if (std::string_view{table} == "kept") {
                std::jthread([h] { h->stop.request_stop(); }).join();
                h->asked = true;
            }
            return SQLITE_OK;
        },
        &hook);
    Maintenance small{f.db, f.paths, f.clock.now(), 0}; // the file here is 8 MiB
    const auto report = small.run(hook.stop.get_token());
    sqlite3_set_authorizer(f.db.raw().getHandle(), nullptr, nullptr);

    REQUIRE(hook.asked);
    CHECK(hook.went_on == 0);
    REQUIRE_FALSE(report.empty());
    const auto& last = report.back();
    CHECK(last.job == "database");
    const auto* error = last.error ? &*last.error : nullptr;
    REQUIRE(error != nullptr);
    CHECK(error->code == Code::interrupted);
    CHECK(f.db.raw().execAndGet("PRAGMA freelist_count").getInt64() > 900); // not vacuumed
    CHECK(f.db.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
    CHECK(f.db.raw().execAndGet("SELECT COUNT(*) FROM kept").getInt() == 1000);
}

TEST_CASE("maintenance: VACUUM waits for a lol.db over 64 MiB and no other live session",
          "[store][concurrency]") {
    Fixture f;
    as_an_older_lol_made_it(f.db);
    // More than a quarter free, but small: rewriting it would buy nothing worth a write lock.
    fill_and_free(f.db);
    CHECK(f.maintenance.database().value() == "checkpointed");

    // Any size, but a session is live in another lol: its saves would wait out the VACUUM.
    const OpenWindow window{f.paths, f.session_in(f.dir.path())};
    Maintenance any_size{f.db, f.paths, f.clock.now(), 0};
    CHECK(any_size.database().value() == "checkpointed (no VACUUM: another lol is live)");
    // This lol's own session does not count.
    const auto mine = SessionLock::acquire(f.paths.locks(), f.session_in(f.dir.path() / "x"));
    REQUIRE(mine);
}

TEST_CASE("maintenance: the WAL is capped, VACUUM's temp goes to a file", "[store]") {
    Fixture f;
    as_an_older_lol_made_it(f.db);
    CHECK(f.db.raw().execAndGet("PRAGMA journal_size_limit").getInt64() == 64LL << 20U);
    Maintenance any_size{f.db, f.paths, f.clock.now(), 0};
    fill_and_free(f.db);
    CHECK(any_size.database().value() == "checkpointed, vacuumed");
    // Checkpointed after the VACUUM: the WAL it wrote is gone, and temp_store is back to RAM.
    std::error_code ec;
    CHECK(fs::file_size(fs::path(f.paths.db().string() + "-wal"), ec) == 0);
    CHECK(f.db.raw().execAndGet("PRAGMA temp_store").getInt() == 2);
}

TEST_CASE("maintenance: one unreadable directory in scratch is skipped, the rest is cleaned",
          "[store]") {
    if (::geteuid() == 0) {
        SKIP("root reads through mode 000");
    }
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    f.session_in(repo);
    const fs::path scratch = repo / "tmp" / "lol";
    write_file(scratch / "locked" / "inside.txt", "x");
    write_file(scratch / "z" / "old.log", "x");
    set_mtime(scratch / "z" / "old.log", f.clock.at() - std::chrono::days(8));
    fs::permissions(scratch / "locked", fs::perms::none);
    auto swept = f.maintenance.scratch();
    fs::permissions(scratch / "locked", fs::perms::owner_all);
    REQUIRE(swept);
    CHECK(*swept == "removed 1 scratch files");
    CHECK_FALSE(fs::exists(scratch / "z" / "old.log"));
    CHECK(fs::exists(scratch / "locked" / "inside.txt"));
}

TEST_CASE("maintenance: a stamp from a clock that was once ahead does not stop it for good",
          "[store]") {
    Fixture f;
    REQUIRE(kv::set(
        f.db, "maintenance_at", std::to_string(to_ms(f.clock.at() + std::chrono::days(300)))));
    CHECK(f.maintenance.claim().value());
    CHECK_FALSE(f.maintenance.claim().value()); // and then once a day again
}

TEST_CASE("maintenance: a repo dir that is gone keeps its sessions for 30 days, while its parent "
          "is there",
          "[store]") {
    Fixture f;
    const fs::path parent = f.dir.path() / "work";
    const fs::path gone = parent / "repo";
    fs::create_directories(gone);
    const auto id = f.session_in(gone);
    fs::remove_all(gone);
    // Day 1: maybe moved, maybe a disk not mounted yet: kept.
    REQUIRE(f.maintenance.sessions());
    CHECK(sessions::get(f.db, id));
    f.clock.advance(std::chrono::days(29));
    REQUIRE(f.maintenance.sessions());
    CHECK(sessions::get(f.db, id));
    // Day 31, its parent still there: it is gone for good.
    f.clock.advance(std::chrono::days(2));
    REQUIRE(f.maintenance.sessions());
    CHECK(sessions::get(f.db, id).error().code == Code::not_found);
}

TEST_CASE("maintenance: retention cut short keeps what it did, and the next start goes on",
          "[store]") {
    // `lol -p` ends while the job runs: with one transaction for all of it, every start would begin
    // again and none would end it.
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    std::vector<std::int64_t> ids;
    for (int i = 0; i < 7; ++i) {
        ids.push_back(f.session_in(repo));
        f.clock.advance(std::chrono::seconds(1));
    }
    f.clock.advance(std::chrono::days(8));

    struct Cut {
        std::stop_source stop;
        int begun = 0;
    } cut;

    REQUIRE(f.maintenance.claim().value());

    sqlite3_trace_v2(
        f.db.raw().getHandle(),
        SQLITE_TRACE_STMT,
        [](unsigned, void* context, void*, void* sql) -> int {
            auto& at = *static_cast<Cut*>(context);
            if (std::string_view{static_cast<const char*>(sql)} == "BEGIN IMMEDIATE" &&
                ++at.begun == 2) {
                at.stop.request_stop(); // lol exits as the second one's turn begins
            }
            return 0;
        },
        &cut);
    const auto report = f.maintenance.run(cut.stop.get_token());
    sqlite3_trace_v2(f.db.raw().getHandle(), 0, nullptr, nullptr);
    REQUIRE(report.size() == 1);
    CHECK(report[0].error.transform([](const Error& e) { return e.code; }) == Code::interrupted);
    CHECK(sessions::latest(f.db, repo.string()).value().size() == 6);
    REQUIRE(f.maintenance.unclaim().value());

    Maintenance next{f.db, f.paths, f.clock.now()};
    REQUIRE(next.claim().value());
    CHECK(next.run().front().summary == "pruned 2 sessions, dropped 0 of deleted dirs");
    const auto left = sessions::latest(f.db, repo.string()).value();
    REQUIRE(left.size() == 4);
    CHECK(left.back().id == ids[3]);
}

TEST_CASE("maintenance: the empty session a killed lol left goes, an open one's stays", "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    const NewSession empty{.cwd = repo.string(), .repo_root = repo.string()};
    const auto open =
        sessions::create(f.db, empty, f.clock.at(), f.paths.locks()).value(); // holds its lock
    const auto killed = sessions::create(f.db, empty, f.clock.at()).value().id;
    REQUIRE(f.maintenance.sessions());
    CHECK(sessions::get(f.db, killed).error().code == Code::not_found);
    CHECK(sessions::get(f.db, open.id));
}

TEST_CASE("maintenance: a repo whose whole mount is missing keeps its sessions", "[store]") {
    Fixture f;
    const fs::path mount = f.dir.path() / "mnt" / "disk";
    fs::create_directories(mount / "repo");
    const auto id = f.session_in(mount / "repo");
    fs::remove_all(mount); // the parent is gone too: an unmounted disk, not a deleted repo
    f.clock.advance(std::chrono::days(30));
    REQUIRE(f.maintenance.sessions());
    CHECK(sessions::get(f.db, id));
}

TEST_CASE("maintenance: runs cut short by quick lol -p exits still get through every job",
          "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    // A window holds a session: the scratch job asks its messages for the old file it found.
    const auto window = SessionLock::acquire(f.paths.locks(), f.session_in(repo)).value();
    const auto old = repo / "tmp" / "lol" / "old.log";
    write_file(old, "x");
    // Each lol exits while the scratch job works: the stop lands as its query starts.
    std::stop_source stop;
    const auto cut_at_scratch = [&stop](Db& db) {
        sqlite3_trace_v2(
            db.raw().getHandle(),
            SQLITE_TRACE_STMT,
            [](unsigned, void* context, void* statement, void*) -> int {
                const char* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
                if (sql != nullptr && std::string_view{sql}.starts_with("WITH RECURSIVE tree")) {
                    static_cast<std::stop_source*>(context)->request_stop();
                }
                return 0;
            },
            &stop);
    };
    const auto jobs_of = [](const std::vector<JobResult>& report) {
        std::vector<std::string> done;
        for (const auto& job : report) {
            if (!job.error) {
                done.push_back(job.job);
            }
        }
        return done;
    };
    cut_at_scratch(f.db);
    REQUIRE(f.maintenance.claim().value());
    CHECK(jobs_of(f.maintenance.run(stop.get_token())) == std::vector<std::string>{"sessions"});
    CHECK(fs::exists(old)); // nobody said yet that no message names it
    REQUIRE(f.maintenance.unclaim().value());
    sqlite3_trace_v2(f.db.raw().getHandle(), 0, nullptr, nullptr);

    // The next short run starts where the last one stopped: sessions is done for today.
    Maintenance next{f.db, f.paths, f.clock.now()};
    REQUIRE(next.claim().value());
    CHECK(jobs_of(next.run()) ==
          std::vector<std::string>{"scratch", "scratchpads", "heavy", "database"});

    // A day later every job is due again.
    f.clock.advance(std::chrono::hours(25));
    Maintenance tomorrow{f.db, f.paths, f.clock.now()};
    REQUIRE(tomorrow.claim().value());
    CHECK(jobs_of(tomorrow.run()).size() == 5);
}

TEST_CASE("maintenance: free pages go back to the disk while another lol is open",
          "[store][concurrency]") {
    Fixture f;
    fill_and_free(f.db);
    REQUIRE(f.db.exec("PRAGMA wal_checkpoint(TRUNCATE)"));
    const auto before = fs::file_size(f.paths.db());
    REQUIRE(before > 2'000'000);
    const auto id = f.session_in(f.dir.path());
    const OpenWindow window{f.paths, id};
    Maintenance any_size{f.db, f.paths, f.clock.now(), 0};
    CHECK(any_size.database().value() == "checkpointed, gave back 2 MB");
    CHECK(f.db.raw().execAndGet("PRAGMA freelist_count").getInt64() == 0);
    CHECK(fs::file_size(f.paths.db()) < before / 4);
    CHECK(f.db.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
    CHECK(sessions::get(f.db, id));
}

TEST_CASE("maintenance: copies of lists in a format no lol here reads any more go", "[store]") {
    Fixture f;
    const std::vector<std::string> go{"catalog:v5:work:https://a.example:openai-chat",
                                      "enriched:catalog:v5:work:https://a.example:openai-chat",
                                      "models.dev:v4",
                                      "models.dev:v4:fetched",
                                      "probe:v2:work:https://a.example"};
    const std::vector<std::string> stay{"catalog:v10:work:https://a.example:openai-chat",
                                        "enriched:catalog:v6:work:https://a.example:openai-chat",
                                        "models.dev:v5",
                                        "models.dev:v5:fetched",
                                        "probe:v3:work:https://a.example",
                                        "epoch.eci:v1", // the only one there is
                                        "forge:/work/catalog:v1",
                                        "default_model"};
    for (const auto& keys : {go, stay}) {
        for (const auto& key : keys) {
            REQUIRE(kv::set(f.db, key, "x"));
        }
    }
    REQUIRE(f.maintenance.database());
    for (const auto& key : go) {
        INFO(key);
        CHECK(kv::get(f.db, key).value() == std::nullopt);
    }
    for (const auto& key : stay) {
        INFO(key);
        CHECK(kv::get(f.db, key).value() == "x");
    }
}

TEST_CASE("maintenance: retention remembers which directory each session's is", "[store]") {
    Fixture f;
    const auto work = f.dir.path() / "work";
    const auto repo = make_repo(work / "shop");
    const auto id = f.session_in(repo); // by a lol that noted nothing
    REQUIRE(f.maintenance.sessions());
    fs::rename(repo, work / "shop-api");
    CHECK(places::adopt(f.db, (work / "shop-api").string(), f.paths.locks()).value() ==
          repo.string());
    CHECK(sessions::get(f.db, id).value().scope == (work / "shop-api").string());
    // Without a session nothing of it stays.
    REQUIRE(sessions::remove(f.db, id));
    REQUIRE(f.maintenance.sessions());
    CHECK(f.db.raw().execAndGet("SELECT COUNT(*) FROM kv WHERE key LIKE 'place:%'").getInt() == 0);
}
