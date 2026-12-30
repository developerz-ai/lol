// The trash empties itself: what goes, and above all what never does. Every "stays" here is a
// user's only copy.
#include "lol/app/worktree_evidence.hpp"
#include "lol/app/worktree_trash.hpp"

#include "support/mounts.hpp"
#include "support/platform.hpp"
#include "support/worktree_fixture.hpp"
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <ranges>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::app;
using namespace lol::app::test;
namespace fs = std::filesystem;
using std::chrono::system_clock;

TEST_CASE("app: a day later the trash lets go of a worktree that holds no only copy",
          "[app][worktree]") {
    Trash t;
    write_file(t.root / ".env", "TOKEN=x\n");
    const auto elsewhere = t.dir.path() / "elsewhere";
    write_file(elsewhere / "libc.so", "the system's\n");
    const auto wt = t.worktree("done");
    write_file(wt / "src/deep/a.cpp", "int a;\n");
    fs::create_symlink("deep/a.cpp", wt / "src/link.cpp");
    t.git.git(wt, {"add", "-A"});
    t.git.git(wt, {"commit", "-q", "-m", "more"});
    const auto commit = t.head(wt);
    fs::create_directories(wt / "build/debug");
    fs::create_symlink(elsewhere / "libc.so", wt / "build/debug/libc.so"); // a build made the link
    cmake_tree(wt / "build/debug", {"lol", "CMakeFiles/lol.dir/main.cpp.o", "ext/sub.a"});
    cmake_tree(wt / "build/debug/ext/tree", {"inner.o"}); // a build tree in a build tree
    {
        std::ofstream log(wt / "build/debug/.ninja_log", std::ios::app);
        log << ninja_line(wt / "build/debug", "libc.so");
    }
    write_file(wt / "tmp/lol/x.log", "a run's log\n");
    REQUIRE(slurp(wt / ".env") == "TOKEN=x\n");
    const auto at = t.trash(wt);

    // For a day it can be taken back as it was.
    const auto whole = Trash::files(at);
    const auto early = t.prune({.now = t.moved + std::chrono::hours{23}});
    CHECK(early.emptied.empty());
    CHECK(t.kept_why(early, at) == "it came to the trash less than a day ago");
    CHECK(Trash::files(at) == whole);

    const auto r = t.prune({.now = t.next_day});
    INFO(t.kept_why(r, at));
    CHECK(t.gone(r, at));
    CHECK(slurp(elsewhere / "libc.so") == "the system's\n"); // the link went, not what it names
    CHECK(slurp(t.root / ".env") == "TOKEN=x\n");
    // Its commits stay, on the branch that got its name with the move.
    const auto branch = "lol/trash/" + at.filename().string();
    CHECK(t.git.git(t.root, {"rev-parse", branch}) == commit + "\n");
    CHECK(t.git.git(t.root, {"show", branch + ":src/deep/a.cpp"}) == "int a;\n");
}

TEST_CASE("app: what is found nowhere else stays in the trash, alone and named",
          "[app][worktree]") {
    Trash t;
    write_file(t.root / ".env", "TOKEN=1\n");
    const auto wt = t.worktree("done");
    for (const auto* name : {"edited.txt", "unwatched.txt", "skipped.txt"}) {
        write_file(wt / name, "as committed\n");
    }
    t.git.git(wt, {"add", "-A"});
    t.git.git(wt, {"commit", "-q", "-m", "more"});
    cmake_tree(wt / "build/debug", {"lol", "app.db", "old.db", "_deps/lib/lib.a"});
    const auto at = t.trash(wt);
    const auto before = t.moved - std::chrono::hours{2};
    std::set<std::string> expected;
    const auto only_here = [&](const std::string& rel, system_clock::time_point when) {
        write_file(at / rel, "only here: " + rel + "\n");
        write_time(at / rel, when);
        expected.insert(rel);
    };

    SECTION("a note, tracked by nothing, new or old") {
        only_here("NOTES", t.after);
        only_here("src/idea.md", before);
        only_here("build/debug/notes.txt", before);
        only_here("build/debug/CMakeFiles/notes.txt", before);
    }
    SECTION("an edit of a tracked file, whatever the index says of it") {
        t.git.git(at, {"update-index", "--assume-unchanged", "unwatched.txt"});
        t.git.git(at, {"update-index", "--skip-worktree", "skipped.txt"});
        for (const auto* name : {"edited.txt", "unwatched.txt", "skipped.txt"}) {
            only_here(name, before);
        }
    }
    SECTION("an output somebody wrote to after the build, or after the move") {
        only_here("build/debug/app.db", t.after);
        // Younger than the last build, though older than the move.
        only_here("build/debug/old.db", t.moved - std::chrono::minutes{1});
    }
    SECTION("the .env the main checkout has another version of by now") {
        write_file(t.root / ".env", "TOKEN=2\n");
        expected.insert(".env");
    }
    SECTION("an .env anywhere else, and what the guards kept") {
        only_here("tmp/lol/kept/calc.py", before);
        only_here("tmp/lol/.env", before);
        only_here("build/debug/.env.local", before);
    }
    SECTION("a scratch file written after the move") {
        only_here("tmp/lol/x.log", t.after);
    }
    SECTION("a link nothing made") {
        fs::create_directory_symlink(t.root, at / "build/debug/cache");
        expected.insert("build/debug/cache");
    }

    std::map<std::string, std::string> content;
    for (const auto& rel : expected) {
        content[rel] = fs::is_regular_file(fs::symlink_status(at / rel)) ? slurp(at / rel) : "";
    }
    for (int pass = 0; pass < 2; ++pass) { // the next pass is no less careful
        const auto r = t.prune({.now = t.next_day});
        CHECK(r.emptied.empty());
        CHECK(Trash::files(at) == expected);
        for (const auto& [rel, bytes] : content) {
            CHECK((bytes.empty() || slurp(at / rel) == bytes));
            CHECK(t.kept_why(r, at).contains(rel));
        }
        CHECK(t.kept_why(r, at).starts_with(std::format("{} left in it: ", expected.size())));
    }
    CHECK(fs::exists(t.root / "README.md")); // nothing was followed out of the trash
    // Taken back: the sources are in git, beside what was only here.
    t.git.git(at, {"restore", "--", "done.txt"});
    CHECK(slurp(at / "done.txt") == "done\n");
}

TEST_CASE("app: a git repository of its own inside a trashed build tree stays whole",
          "[app][worktree]") {
    Trash t;
    const auto wt = t.worktree("done");
    cmake_tree(wt / "build/debug", {"lol", "_deps/lib/lib.a", "_deps/lib/README.md"});
    const auto at = t.trash(wt);
    const auto lib = at / "build/debug/_deps/lib";
    t.git.git(lib, {"init", "-q", "-b", "main"});
    t.git.git(lib, {"add", "-A"});
    t.git.git(lib, {"commit", "-q", "-m", "a fix nobody pushed"});
    const auto commit = t.head(lib);

    const auto r = t.prune({.now = t.next_day});
    CHECK(t.kept_why(r, at) == "1 left in it: build/debug/_deps/lib/");
    CHECK_FALSE(fs::exists(at / "build/debug/lol"));
    CHECK(slurp(lib / "lib.a") == "built"); // named in the .ninja_log around it, and still not ours
    CHECK(t.head(lib) == commit);
    CHECK(t.git.git(lib, {"status", "--porcelain"}).empty());
}

TEST_CASE("app: a tracked file whose bytes no commit has stays, though git calls it unchanged",
          "[app][worktree]") {
    Trash t;
    // A filter takes a notebook's output off before git stores it.
    t.git.git(t.root, {"config", "filter.strip.clean", "grep -v ^out:"});
    write_file(t.root / ".gitattributes", "*.nb filter=strip\n");
    t.git.git(t.root, {"add", "-A"});
    t.git.git(t.root, {"commit", "-q", "-m", "filter"});
    t.git.git(t.root, {"push", "-q", "origin", "main"});
    const auto wt = t.worktree("done");
    write_file(wt / "a.nb", "code\nout: a day of training\n");
    t.git.git(wt, {"add", "-A"});
    t.git.git(wt, {"commit", "-q", "-m", "notebook"});
    const auto at = t.trash(wt);
    REQUIRE(t.git.git(at, {"status", "--porcelain"}).empty());

    const auto r = t.prune({.now = t.next_day});
    CHECK(t.kept_why(r, at) == "1 left in it: a.nb");
    CHECK(slurp(at / "a.nb") == "code\nout: a day of training\n");
}

TEST_CASE("app: an .env is no copy when the main checkout's is only a link to it",
          "[app][worktree]") {
    Trash t;
    write_file(t.root / ".env", "TOKEN=x\n");
    const auto at = t.trash(t.worktree("done"));
    fs::remove(t.root / ".env");
    fs::create_symlink(at / ".env", t.root / ".env");

    const auto r = t.prune({.now = t.next_day});
    CHECK(t.kept_why(r, at) == "1 left in it: .env");
    CHECK(slurp(t.root / ".env") == "TOKEN=x\n");
}

TEST_CASE("app: a trashed worktree somebody holds, or git holds something of, is not touched",
          "[app][worktree]") {
    Trash t;
    const auto wt = t.worktree("done");
    const auto side = t.head(t.worktree("side")); // a commit to merge
    cmake_tree(wt / "build/debug", {"lol"});
    auto at = t.trash(wt);
    const auto branch = "lol/trash/" + at.filename().string();
    PruneOptions options{.now = t.next_day};
    std::string why;
    lol::tools::UniqueFd held;
    const Back back;

    SECTION("a detached HEAD") {
        t.git.git(at, {"checkout", "-q", "--detach"});
        why = "a detached HEAD: its commits may be on no branch";
    }
    SECTION("a branch that is gone") {
        t.git.git(t.root, {"update-ref", "-d", "refs/heads/" + branch});
        why = "git cannot say what is staged in it";
    }
    SECTION("a commit on no branch") {
        t.git.git(at, {"checkout", "-q", "--detach"});
        write_file(at / "idea.txt", "an experiment\n");
        t.git.git(at, {"add", "-A"});
        t.git.git(at, {"commit", "-q", "-m", "idea"});
        const auto idea = t.head(at);
        t.git.git(at, {"checkout", "-q", branch});
        why = std::format("commit {} is on no branch: only this worktree's history has it",
                          idea.substr(0, 12));
    }
    SECTION("an edit that is only staged") {
        write_file(at / "done.txt", "only in the index\n");
        t.git.git(at, {"add", "done.txt"});
        write_file(at / "done.txt", "done\n"); // the file is as committed again
        why = "edits are staged in it";
    }
    SECTION("an open merge that leaves its status clean") {
        t.git.git(at, {"merge", "-q", "--no-commit", "-s", "ours", side});
        why = "git's record of it holds `MERGE_";
    }
    SECTION("a ref of its own") {
        t.git.git(at, {"update-ref", "refs/worktree/idea", side});
        why = "git's record of it holds `refs`";
    }
    SECTION("git worktree lock: keep this one") {
        t.git.git(t.root, {"worktree", "lock", at.string()});
        why = "git's record of it holds `locked`";
    }
    SECTION("a shell in it") {
        fs::current_path(at / "build");
        why = "a process is running inside it";
    }
    SECTION("a live session") {
        options.in_use = [&](const fs::path& p) { return same(p, at); };
        why = "a live session holds it";
    }
    SECTION("another lol that empties it") {
        held = lol::tools::UniqueFd(::open(at.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        REQUIRE(::flock(held.get(), LOCK_EX | LOCK_NB) == 0);
        why = "another lol is at work in it";
    }
    SECTION("its .git file is gone: git would take the main checkout for it") {
        fs::remove(at / ".git");
        why = "git does not know it as a worktree";
    }
    SECTION("a name lol did not give it") {
        const auto own = at.parent_path() / "2024-notes";
        t.git.git(t.root, {"worktree", "move", at.string(), own.string()});
        at = own;
        why = "lol did not move it to the trash";
    }
    SECTION("no worktree of git's") {
        const auto own = at.parent_path() / std::format("{}-x", system_clock::to_time_t(t.moved));
        fs::rename(at, own);
        at = own;
        why = "git has no worktree there";
    }

    const auto whole = Trash::files(at);
    const auto r = t.prune(options);
    CHECK(r.emptied.empty());
    CHECK(Trash::files(at) == whole);
    CHECK(slurp(at / "build/debug/lol") == "built");
    CHECK(t.kept_why(r, at).starts_with(why));
}

TEST_CASE("app: a file is removed through the directory it was found in, never through a link",
          "[app][worktree]") {
    const TempDir dir;
    const auto top = dir.path() / "top";
    const auto outside = dir.path() / "outside";
    write_file(top / "build/lol", "built");
    write_file(outside / "lol", "somebody's");
    write_file(outside / "sub/lol", "somebody's");
    const lol::tools::UniqueFd fd(::open(top.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    REQUIRE(fd);
    const auto seen = [&](const fs::path& p) {
        struct stat st{};
        REQUIRE(::lstat(p.c_str(), &st) == 0);
        return st;
    };
    const auto built = seen(top / "build/lol");
    const auto theirs = seen(outside / "lol");
    const std::string no_blob(40, '0');
    // `build` is swapped for a link out of the trash after it was looked at.
    fs::rename(top / "build", top / "was");
    fs::create_directory_symlink(outside, top / "build");

    worktrees::Unlinker unlinker(fd.get());
    unlinker.drop_seen("build/lol", built);
    unlinker.drop_seen("build/lol", theirs);
    unlinker.drop_seen("build/sub/lol", seen(outside / "sub/lol"));
    unlinker.drop_seen("was/../../outside/lol", theirs);
    unlinker.drop_blob("was/lol", no_blob);
    unlinker.drop_dir("build/sub");
    write_file(top / "was/lol", "written since");
    unlinker.drop_seen("was/lol", built);
    CHECK(unlinker.dropped() == 0);
    CHECK(unlinker.refused().empty());
    CHECK(slurp(outside / "lol") == "somebody's");
    CHECK(slurp(outside / "sub/lol") == "somebody's");
    CHECK(slurp(top / "was/lol") == "written since");

    unlinker.drop_seen("build", seen(top / "build")); // the link itself
    unlinker.drop_seen("was/lol", seen(top / "was/lol"));
    unlinker.drop_dir("was");
    CHECK(unlinker.dropped() == 2);
    CHECK(fs::is_empty(top));
    CHECK(slurp(outside / "lol") == "somebody's");
}

TEST_CASE("app: what is mounted into a worktree is not looked into, and nothing in it goes",
          "[app][worktree]") {
    const std::string mounted = lol::test::kMountedEverywhere;
    REQUIRE_FALSE(fs::is_empty("/" + mounted));
    std::vector<std::string> seen;
    worktrees::each_file("/", mounted, [&](const fs::path& file) {
        seen.push_back(file.generic_string());
        return seen.size() < 2;
    });
    CHECK(seen == std::vector<std::string>{mounted + "/"});

    const TempDir dir;
    const auto tree = dir.path() / "tree";
    const auto data = dir.path() / "data"; // an sshfs, a bind mount: somebody's, elsewhere
    write_file(tree / "tmp/lol/x.log", "a run's log\n");
    fs::create_directories(tree / "tmp/lol/data");
    write_file(data / "sub/keep.txt", "mine\n");
    const auto ran = lol::test::with_bind_mount(data, tree / "tmp/lol/data", [&] {
        std::set<std::string> found;
        worktrees::each_file(tree, {}, [&](const fs::path& file) {
            found.insert(file.generic_string());
            return true;
        });
        worktrees::Evidence evidence{tree, dir.path(), {}, {}, lol::app::RunCommand{}};
        if (found != std::set<std::string>{"tmp/lol/data/", "tmp/lol/x.log"} ||
            evidence.again("tmp/lol/data/")) {
            return 1;
        }
        struct stat kept{};
        if (::lstat((tree / "tmp/lol/data/sub/keep.txt").c_str(), &kept) != 0) {
            return 2;
        }
        const lol::tools::UniqueFd top(::open(tree.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        worktrees::Unlinker unlinker(top.get());
        unlinker.drop_seen("tmp/lol/data/sub/keep.txt", kept);
        unlinker.drop_dir("tmp/lol/data/sub");
        return unlinker.dropped() == 0 ? 0 : 3;
    });
    if (!ran) {
        SKIP("the kernel refuses an unprivileged user and mount namespace or a bind mount in it");
    }
    CHECK(*ran == 0);
    CHECK(slurp(data / "sub/keep.txt") == "mine\n");
}

TEST_CASE("app: an old file that somebody puts into the trash after the move stays",
          "[app][worktree]") {
    Trash t;
    const auto wt = t.worktree("done");
    cmake_tree(wt / "build/debug", {"lol", "a.o"});
    write_file(wt / "tmp/lol/x.log", "a run's log\n");
    // The move is now, so that what comes after it does.
    t.moved = next_second(t.dir.path());
    t.next_day = t.moved + std::chrono::hours{25};
    const auto at = t.trash(wt);
    // `mv` and `cp -p` keep the time a file was written: long before the move.
    for (const auto* rel : {"build/debug/lol", "tmp/lol/mine.log"}) {
        const auto mine = t.dir.path() / "mine";
        write_file(mine, "mine\n");
        write_time(mine, t.moved - std::chrono::hours{2});
        fs::rename(mine, at / rel);
    }
    const auto r = t.prune({.now = t.next_day});
    CHECK(Trash::files(at) == std::set<std::string>{"build/debug/lol", "tmp/lol/mine.log"});
    CHECK(t.kept_why(r, at) == "2 left in it: build/debug/lol, tmp/lol/mine.log");
    CHECK(slurp(at / "build/debug/lol") == "mine\n");
}

TEST_CASE(
    "app: what the system will not let go is said once, the rest goes, and the next pass ends "
    "it",
    "[app][worktree]") {
    if (::geteuid() == 0) {
        SKIP("root may remove everything");
    }
    Trash t;
    const auto wt = t.worktree("done");
    cmake_tree(wt / "build/debug", {"lol", "docker/a.o", "docker/b.o", "docker/c.o"});
    const auto at = t.trash(wt);
    const auto locked = at / "build/debug/docker"; // as a container leaves it: not ours to change
    fs::permissions(locked, fs::perms::owner_read | fs::perms::owner_exec);

    const auto r = t.prune({.now = t.next_day});
    const auto why = t.kept_why(r, at);
    fs::permissions(locked, fs::perms::owner_all);
    CHECK(why.ends_with(" cannot be removed (Permission denied), nor can 2 more"));
    CHECK_FALSE(fs::exists(at / "build/debug/lol"));
    CHECK_FALSE(fs::exists(at / "done.txt"));
    // What proves the three is still there, so they are known for what they are once they may go.
    CHECK(fs::exists(at / "build/debug/.ninja_log"));
    const auto next = t.prune({.now = t.next_day});
    INFO(t.kept_why(next, at));
    CHECK(t.gone(next, at));
}

TEST_CASE("app: an emptying cut short anywhere is ended by the next pass, and loses nothing",
          "[app][worktree][concurrency]") {
    Trash t;
    const auto wt = t.worktree("done");
    std::vector<std::string> outputs;
    for (int i = 0; i < 400; ++i) {
        outputs.push_back(std::format("obj/{}/{}.o", i % 20, i));
        write_file(wt / std::format("src/{}/{}.cpp", i % 20, i), std::format("int i{};\n", i));
    }
    t.git.git(wt, {"add", "-A"});
    t.git.git(wt, {"commit", "-q", "-m", "sources"});
    cmake_tree(wt / "build/debug", outputs);
    const auto at = t.trash(wt);
    write_file(at / "build/debug/notes.txt", "mine\n");
    const auto before = Trash::files(at).size();

    SECTION("lol ends in the middle of it") {
        std::stop_source stop;
        const RunCommand run = t.git.runner();
        std::expected<PruneReport, Error> cut = PruneReport{};
        std::atomic<bool> ended{false};
        {
            std::jthread pass([&] {
                cut = prune_worktrees(
                    t.root,
                    {.base = "origin/main", .stop = stop.get_token(), .now = t.next_day},
                    run);
                ended = true;
            });
            // Wherever this lands, what follows must hold.
            while (!ended && fs::exists(at / "src/0/0.cpp") &&
                   fs::exists(at / "build/debug/obj/0/0.o")) {
                std::this_thread::yield();
            }
            stop.request_stop();
        }
        REQUIRE(cut.has_value());
        CHECK(cut->emptied.empty());
        CHECK(Trash::files(at).size() < before);
    }
    SECTION("a kill between the outputs and what proves them") {
        fs::remove_all(at / "build/debug/obj/3");
        fs::remove_all(at / "src/7");
    }
    SECTION("a kill among the proofs") {
        fs::remove_all(at / "build/debug/obj");
        fs::remove(at / "build/debug/.ninja_log");
        fs::remove(at / "build/debug/build.ninja");
    }
    CHECK(slurp(at / "build/debug/notes.txt") == "mine\n");
    auto r = t.prune({.now = t.next_day});
    CHECK(t.kept_why(r, at) == "1 left in it: build/debug/notes.txt");
    // Its owner took it out: now nothing is left of the worktree.
    fs::remove(at / "build/debug/notes.txt");
    r = t.prune({.now = t.next_day});
    INFO(t.kept_why(r, at));
    CHECK(t.gone(r, at));
}

TEST_CASE("app: a stop asked for before it begins leaves the trash as it is", "[app][worktree]") {
    Trash t;
    const auto wt = t.worktree("done");
    cmake_tree(wt / "build/debug", {"lol"});
    const auto at = t.trash(wt);
    std::stop_source stop;
    const RunCommand stopping = [&](std::span<const std::string> argv, const fs::path& cwd) {
        auto r = t.git.runner()(argv, cwd);
        if (std::ranges::contains(argv, "ls-tree")) { // the last thing asked before the first file
            stop.request_stop();
        }
        return r;
    };
    const auto r = prune_worktrees(
        t.root, {.base = "origin/main", .stop = stop.get_token(), .now = t.next_day}, stopping);
    REQUIRE(r.has_value());
    CHECK(t.kept_why(*r, at) == "cut short as lol ended: the next pass goes on");
    CHECK(fs::exists(at / ".git"));
    CHECK(Trash::files(at).size() + 1 >= 5);
    CHECK(t.gone(t.prune({.now = t.next_day}), at));
}

TEST_CASE("app: a worktree whose directory is gone from the trash leaves git's record to git",
          "[app][worktree]") {
    Trash t;
    const auto at = t.trash(t.worktree("done"));
    fs::remove_all(at);
    fs::create_directories(at); // a kill between its .git file and the directory
    const auto r = t.prune({.now = t.next_day});
    CHECK(t.kept_why(r, at).starts_with("its directory is gone"));
    CHECK_FALSE(fs::exists(at));
    CHECK(t.git.git(t.root, {"worktree", "list"}).contains(at.filename().string()));
}

TEST_CASE("app: two lols that empty the trash at once lose nothing",
          "[app][worktree][concurrency]") {
    Trash t;
    const auto plain = t.worktree("plain");
    const auto noted = t.worktree("noted");
    std::vector<fs::path> at;
    for (const auto& wt : {plain, noted}) {
        cmake_tree(wt / "build/debug", {"lol", "a.o", "b.o"});
        at.push_back(t.trash(wt));
    }
    write_file(at[1] / "NOTES", "mine\n");
    GitRunner a{t.dir.path()};
    GitRunner b{t.dir.path()};
    const PruneOptions options{.base = "origin/main", .now = t.next_day};
    std::expected<PruneReport, Error> ra = PruneReport{};
    std::expected<PruneReport, Error> rb = PruneReport{};
    {
        const std::jthread ta([&] { ra = prune_worktrees(t.root, options, a.runner()); });
        const std::jthread tb([&] { rb = prune_worktrees(t.root, options, b.runner()); });
    }
    REQUIRE(ra.has_value());
    REQUIRE(rb.has_value());
    // Whoever was second passed by; a pass alone finds what that left.
    const auto last = t.prune({.now = t.next_day});
    CHECK_FALSE(fs::exists(at[0]));
    CHECK(ra->emptied.size() + rb->emptied.size() + last.emptied.size() == 1);
    CHECK(Trash::files(at[1]) == std::set<std::string>{"NOTES"});
    CHECK(slurp(at[1] / "NOTES") == "mine\n");
}
