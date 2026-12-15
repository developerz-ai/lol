#include "lol/store/heavy.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/snapshots.hpp"

#include "support/store_fakes.hpp"
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>

using namespace lol::store;
using lol::store::test::FakeClock;
using lol::store::test::FakeGhRunner;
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
    FakeGhRunner runner;
    Paths paths = lol::store::test::paths_of(dir);
    Db db = Db::open(paths.db()).value();
    Maintenance maintenance{db, runner, paths, clock.now()};

    std::int64_t session_in(const fs::path& repo) {
        return sessions::create(db, {.cwd = repo.string(), .repo_root = repo.string()}, clock.at())
            .value()
            .id;
    }
};

// Every path of a repo outside .git and .claude/worktrees: what maintenance must never touch.
std::vector<std::string> tree_of(const fs::path& root) {
    std::vector<std::string> out;
    for (const auto& e : fs::recursive_directory_iterator(root)) {
        const std::string rel = fs::relative(e.path(), root).string();
        if (!rel.starts_with(".git") && !rel.starts_with(".claude/worktrees")) {
            out.push_back(rel);
        }
    }
    std::ranges::sort(out);
    return out;
}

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
    Maintenance other(f.db, f.runner, f.paths, f.clock.now());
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
    const auto repo = make_repo(f.dir.path() / "repo");
    const auto live = f.session_in(repo);
    auto snaps = Snapshots::for_repo(f.runner, f.paths, repo);
    REQUIRE(snaps.take(live));
    REQUIRE(snaps.take(live + 100)); // a session the DB no longer has

    const auto other = make_repo(f.dir.path() / "other");
    auto orphaned = Snapshots::for_repo(f.runner, f.paths, other);
    REQUIRE(orphaned.take(live + 200));

    REQUIRE(f.maintenance.snapshots());
    CHECK(snaps.sessions().value() == std::vector<std::int64_t>{live});
    CHECK_FALSE(fs::exists(orphaned.git_dir())); // nothing left in it: the store is deleted
    REQUIRE(f.maintenance.snapshots());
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
    write_file(repo / "tmp" / "keep-me.txt", "x");    // tmp/ but not tmp/lol/
    write_file(repo / "src" / "old-source.cpp", "x"); // the repo itself
    write_file(f.dir.path() / "outside" / "old.txt", "x");
    fs::create_directory_symlink(f.dir.path() / "outside", scratch / "escape");
    write_file(f.paths.cache / "abc" / "old.bin", "x");
    for (const fs::path& p : {scratch / "out" / "old.log",
                              scratch / "clones" / "a" / "old.txt",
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
    CHECK(fs::exists(repo / "tmp" / "keep-me.txt"));
    CHECK(fs::exists(repo / "src" / "old-source.cpp"));
    CHECK(fs::exists(f.dir.path() / "outside" / "old.txt"));
    CHECK(fs::is_symlink(scratch / "escape"));
    CHECK_FALSE(fs::exists(f.paths.cache / "abc" / "old.bin"));
    CHECK(f.maintenance.scratch().value() == "removed 0 scratch files");
}

TEST_CASE("maintenance: logs keeps the 5 newest files", "[store]") {
    Fixture f;
    for (int i = 0; i < 8; ++i) {
        const fs::path log = f.paths.logs() / std::format("lol.{}.log", i);
        write_file(log, "x");
        set_mtime(log, f.clock.at() - std::chrono::hours(10 - i));
    }
    CHECK(f.maintenance.logs().value() == "removed 3 old logs");
    CHECK_FALSE(fs::exists(f.paths.logs() / "lol.0.log"));
    CHECK(fs::exists(f.paths.logs() / "lol.7.log"));
    CHECK(f.maintenance.logs().value() == "removed 0 old logs");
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

TEST_CASE("maintenance: worktrees removes merged or PR-closed clean ones, keeps the rest",
          "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    f.session_in(repo);
    auto add = [&](const std::string& name) {
        const fs::path path = repo / ".claude" / "worktrees" / name;
        git(repo, {"worktree", "add", "--quiet", path.string(), "-b", "lol/" + name});
        return path;
    };
    auto commit = [&](const fs::path& tree, const std::string& file) {
        write_file(tree / file, file);
        git(tree, {"add", "-A"});
        git(tree, {"commit", "--quiet", "-m", file});
        return git(tree, {"rev-parse", "HEAD"}).out.substr(0, 40);
    };
    const auto merged = add("merged");     // no commits: HEAD is on main
    const auto squashed = add("squashed"); // PR merged by squash: gh says so
    const auto unpushed = add("unpushed"); // PR merged, but a commit after the push
    const auto open_pr = add("open");      // unmerged, PR open
    const auto dirty = add("dirty");       // merged but has an uncommitted file
    write_file(dirty / "wip.txt", "wip");
    const auto squashed_head = commit(squashed, "s.txt");
    const auto pushed_head = commit(unpushed, "u1.txt");
    commit(unpushed, "u2.txt");
    commit(open_pr, "o.txt");
    git(repo, {"branch", "lol/old-merged"}); // a merged lol branch with no worktree

    auto gh_query = [](const std::string& branch) {
        return "gh pr list --head " + branch +
               R"( --state all --json state,headRefOid --jq .[] | select(.state != "OPEN") | .headRefOid)";
    };
    f.runner.script(gh_query("lol/squashed"),
                    Output{.exit_code = 0, .out = squashed_head + "\n", .err = ""});
    f.runner.script(gh_query("lol/unpushed"),
                    Output{.exit_code = 0, .out = pushed_head + "\n", .err = ""});
    f.runner.script(gh_query("lol/open"), Output{.exit_code = 0, .out = "", .err = ""});

    const auto repo_files_before = tree_of(repo);
    auto done = f.maintenance.worktrees();
    REQUIRE(done);
    CHECK(*done == "removed 2 worktrees, 3 lol branches");
    CHECK_FALSE(fs::exists(merged));
    CHECK_FALSE(fs::exists(squashed));
    CHECK(fs::exists(unpushed));
    CHECK(fs::exists(open_pr));
    CHECK(fs::exists(dirty / "wip.txt"));
    const std::string branches = git(repo, {"branch", "--format=%(refname:short)"}).out;
    CHECK(branches.find("lol/merged") == std::string::npos);
    CHECK(branches.find("lol/squashed") == std::string::npos);
    CHECK(branches.find("lol/old-merged") == std::string::npos);
    CHECK(branches.find("lol/unpushed") != std::string::npos);
    CHECK(branches.find("lol/dirty") != std::string::npos);
    CHECK(tree_of(repo) == repo_files_before);

    CHECK(f.maintenance.worktrees().value() == "removed 0 worktrees, 0 lol branches");
}

TEST_CASE("maintenance: a missing gh only means no PR info", "[store]") {
    Fixture f;
    const auto repo = make_repo(f.dir.path() / "repo");
    f.session_in(repo);
    const fs::path tree = repo / ".claude" / "worktrees" / "x";
    git(repo, {"worktree", "add", "--quiet", tree.string(), "-b", "lol/x"});
    write_file(tree / "a", "a");
    git(tree, {"add", "-A"});
    git(tree, {"commit", "--quiet", "-m", "a"});
    CHECK(f.maintenance.worktrees().value() == "removed 0 worktrees, 0 lol branches");
    CHECK(fs::exists(tree));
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
