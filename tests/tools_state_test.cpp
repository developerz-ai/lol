#include "lol/tools/fs.hpp"
#include "lol/tools/state.hpp"

#include "support/tools_fakes.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <thread>

using namespace lol::tools;

TEST_CASE("check_fresh: unread, changed on disk, then fresh", "[tools][state]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "a.txt", "one\n");
    FileState fs;
    auto unread = fs.check_fresh(p);
    REQUIRE_FALSE(unread);
    CHECK(unread.error().find("read it first") != std::string::npos);
    fs.record(p, "one\n", FileOp::read);
    CHECK(fs.check_fresh(p));
    put(dir, "a.txt", "two\n");
    auto stale = fs.check_fresh(p);
    REQUIRE_FALSE(stale);
    CHECK(stale.error().find("changed on disk since you read it") != std::string::npos);
    fs.record(p, "two\n", FileOp::write);
    CHECK(fs.check_fresh(p));
}

TEST_CASE("file state is bounded", "[tools][state]") {
    FileState fs;
    for (std::size_t i = 0; i <= FileState::kMaxEntries; ++i) {
        fs.record(std::filesystem::path("/x") / std::to_string(i), "c", FileOp::read);
    }
    CHECK_FALSE(fs.seen("/x/0"));
    CHECK(fs.seen(std::filesystem::path("/x") / std::to_string(FileState::kMaxEntries)));
}

TEST_CASE("reminders drain once and wake on push", "[tools][state]") {
    Reminders r;
    int wakes = 0;
    r.on_push([&] { ++wakes; });
    r.push("a");
    r.push("b");
    CHECK(wakes == 2);
    CHECK(r.drain_block() == "\n<lol-reminder>a</lol-reminder>\n<lol-reminder>b</lol-reminder>");
    CHECK(r.drain().empty());
}

TEST_CASE("reminders are safe to push from many threads", "[tools][state][concurrency]") {
    Reminders r;
    std::vector<std::jthread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&r] {
            for (int i = 0; i < 250; ++i) {
                r.push("x");
            }
        });
    }
    threads.clear();
    CHECK(r.drain().size() == 1000);
}

TEST_CASE("write_atomic keeps the mode and leaves no temp file behind", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "run.sh", "old");
    REQUIRE(::chmod(p.c_str(), 0750) == 0);
    REQUIRE(write_atomic(p, "new"));
    CHECK(slurp(dir, "run.sh") == "new");
    struct stat st{};
    REQUIRE(::stat(p.c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0750);
    CHECK(std::distance(std::filesystem::directory_iterator(dir.path()), {}) == 1);
}

TEST_CASE("write_private is 0600, over a file that was open too", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "old.txt", "old");
    REQUIRE(::chmod(p.c_str(), 0644) == 0);
    for (const auto& file : {p, dir / "new.txt"}) {
        const auto umask = ::umask(0600); // takes the owner's bits away
        const auto wrote = write_private(file, "secret");
        ::umask(umask);
        REQUIRE(wrote);
        CHECK(slurp(dir, file.filename().string()) == "secret");
        struct stat st{};
        REQUIRE(::stat(file.c_str(), &st) == 0);
        CHECK((st.st_mode & 07777) == 0600);
    }
}

TEST_CASE("write_atomic refuses a hard-linked file and writes through a symlink", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto target = put(dir, "real.txt", "a");
    std::filesystem::create_hard_link(target, dir / "hard.txt");
    const auto refused = write_atomic(dir / "hard.txt", "shared");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("2 hard links") != std::string::npos);
    CHECK(slurp(dir, "real.txt") == "a");
    std::filesystem::remove(dir / "hard.txt");

    std::filesystem::create_symlink(target, dir / "link.txt");
    REQUIRE(write_atomic(dir / "link.txt", "via link"));
    CHECK(std::filesystem::is_symlink(dir / "link.txt"));
    CHECK(slurp(dir, "real.txt") == "via link");
}

TEST_CASE("resolve_dirs refuses `..` after a file, as the kernel does (ENOTDIR)", "[tools][fs]") {
    lol::test::TempDir dir;
    (void)put(dir, "file", "x");
    (void)put(dir, "victim", "keep");
    const auto refused = resolve_dirs(dir / "file" / ".." / "victim");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("is not a directory") != std::string::npos);
    REQUIRE_FALSE(write_atomic(dir / "file" / ".." / "victim", "new"));
    CHECK(slurp(dir, "victim") == "keep");
}

TEST_CASE("resolve_dirs refuses `..` after a missing component and follows symlinks first",
          "[tools][fs]") {
    lol::test::TempDir dir;
    const auto refused = resolve_dirs(dir / "missing" / ".." / "x");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("missing does not exist") != std::string::npos);
    std::filesystem::create_directories(dir / "real" / "sub");
    std::filesystem::create_directory_symlink(dir / "real" / "sub", dir / "alias");
    const auto real = std::filesystem::canonical(dir.path() / "real");
    CHECK(resolve_dirs(dir / "alias" / "..").value_or(std::filesystem::path()) == real);
    CHECK(resolve_dirs(dir / "new" / "deeper").value_or(std::filesystem::path()) ==
          std::filesystem::canonical(dir.path()) / "new" / "deeper");
}

TEST_CASE("write_atomic through a dangling symlink creates its target and keeps the link",
          "[tools][fs]") {
    lol::test::TempDir dir;
    std::filesystem::create_directories(dir / "sub");
    std::filesystem::create_symlink("sub/new.txt", dir / "link.txt");
    REQUIRE(write_atomic(dir / "link.txt", "made"));
    CHECK(std::filesystem::is_symlink(dir / "link.txt"));
    CHECK(slurp(dir, "sub/new.txt") == "made");

    std::filesystem::create_symlink("loop", dir / "loop");
    auto loop = write_atomic(dir / "loop", "x");
    REQUIRE_FALSE(loop);
    CHECK(loop.error().find("too many levels") != std::string::npos);
}

TEST_CASE("write_atomic fails with a named error in a missing directory", "[tools][fs]") {
    lol::test::TempDir dir;
    auto r = write_atomic(dir / "no" / "such" / "f.txt", "x");
    REQUIRE_FALSE(r);
    CHECK(r.error().find("create failed") != std::string::npos);
}

TEST_CASE("binary sniff follows git: NUL in the first 8 KiB", "[tools][fs]") {
    CHECK_FALSE(looks_binary("plain text"));
    CHECK(looks_binary(std::string("a\0b", 3)));
    std::string late(9000, 'a');
    late[8500] = '\0';
    CHECK_FALSE(looks_binary(late));
}

TEST_CASE("path locks serialise one path and are dropped when unused", "[tools][fs][concurrency]") {
    lol::test::TempDir dir;
    PathLocks locks;
    int inside = 0;
    int max_inside = 0;
    std::mutex m;
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                for (int i = 0; i < 50; ++i) {
                    auto g = locks.lock(dir / "same.txt");
                    {
                        const std::scoped_lock l(m);
                        max_inside = std::max(max_inside, ++inside);
                    }
                    std::this_thread::yield();
                    const std::scoped_lock l(m);
                    --inside;
                }
            });
        }
    }
    CHECK(max_inside == 1);
    CHECK(locks.size() == 0);
    auto a = locks.lock(dir / "a");
    auto b = locks.lock(dir / "b"); // different paths do not block each other
    CHECK(locks.size() == 2);
}

TEST_CASE("two hard links to one file share one lock", "[tools][fs][concurrency]") {
    lol::test::TempDir dir;
    const auto target = put(dir, "real.txt", "x");
    std::filesystem::create_hard_link(target, dir / "hard.txt");
    CHECK(lock_key(target) == lock_key(dir / "hard.txt"));
    CHECK(lock_key(target) != lock_key(dir / "other.txt"));
    PathLocks locks;
    std::atomic<bool> second{false};
    std::jthread other; // outlives the guard: joining while it is held would deadlock
    {
        auto g = locks.lock(target);
        CHECK(locks.size() == 2); // its name and its inode
        other = std::jthread([&] {
            auto h = locks.lock(dir / "hard.txt");
            second = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK_FALSE(second.load()); // the other link waits on the shared inode
    }
    other.join();
    CHECK(second.load());
}

TEST_CASE("a path lock outlives a rename that replaces the file's inode",
          "[tools][fs][concurrency]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "f.txt", "old");
    PathLocks locks;
    std::atomic<bool> third{false};
    std::jthread other; // outlives the guard: joining while it is held would deadlock
    {
        auto first = locks.lock(p);
        // what an atomic write does: a new inode renamed over the name
        const auto tmp = put(dir, "f.txt.tmp", "new");
        std::filesystem::rename(tmp, p);
        other = std::jthread([&] {
            auto g = locks.lock(p); // the new inode, the same name
            third = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK_FALSE(third.load());
    }
    other.join();
    CHECK(third.load());
}

TEST_CASE("read_file stops at its cap instead of loading a file that grew", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto p = put(dir, "big.log", std::string(100, 'x'));
    const auto over = read_file_upto(p, 10);
    REQUIRE(over.has_value());
    CHECK_FALSE(over->has_value());
    const auto named = read_file(p, 10);
    REQUIRE_FALSE(named.has_value());
    CHECK(named.error().find("over 10 bytes") != std::string::npos);
    CHECK(read_file(p, 100).value_or("") == std::string(100, 'x'));
}

TEST_CASE("write_target resolves a symlinked directory before `..`, as the kernel does",
          "[tools][fs]") {
    lol::test::TempDir dir;
    (void)put(dir, "real/file", "REAL");
    std::filesystem::create_directories(dir / "real" / "sub");
    (void)put(dir, "file", "OTHER"); // what a lexical `alias/..` would name
    std::filesystem::create_directory_symlink(dir / "real" / "sub", dir / "alias");
    std::filesystem::create_symlink("alias/../file", dir / "link");
    const auto real = std::filesystem::canonical(dir.path() / "real") / "file";
    CHECK(write_target(dir / "link").value_or(std::filesystem::path()) == real);
    REQUIRE(write_atomic(dir / "link", "new"));
    CHECK(slurp(dir, "real/file") == "new"); // the file a read through the link sees
    CHECK(slurp(dir, "file") == "OTHER");    // never the unrelated neighbour
    CHECK(std::filesystem::is_symlink(dir / "link"));
}

TEST_CASE("resolve expands only ~ and ~/, never a name that starts with ~", "[tools][state]") {
    const lol::test::ScopedEnv env({{"HOME", "/tmp/lol-home"}});
    lol::test::ToolHarness h;
    const auto ctx = h.ctx();
    CHECK(ctx.resolve("~notes") == h.dir.path() / "~notes");
    CHECK(ctx.resolve("~") == std::filesystem::path("/tmp/lol-home"));
    CHECK(ctx.resolve("~/a/b.txt") == std::filesystem::path("/tmp/lol-home/a/b.txt"));
    CHECK(ctx.resolve("rel.txt") == h.dir.path() / "rel.txt");
}

TEST_CASE("resolve applies `..` after a symlinked directory the kernel's way", "[tools][state]") {
    lol::test::ToolHarness h;
    std::filesystem::create_directories(h.dir / "real" / "sub");
    std::filesystem::create_directory_symlink(h.dir / "real" / "sub", h.dir / "alias");
    const auto ctx = h.ctx();
    const auto real = std::filesystem::canonical(h.dir.path() / "real");
    CHECK(ctx.resolve("alias/../file") == real / "file"); // never the cwd's `file`
    std::filesystem::create_directories(h.dir / "sub");
    CHECK(ctx.resolve("sub/../x.txt") == std::filesystem::canonical(h.dir.path()) / "x.txt");
    // a `..` past a directory that is not there stays as given: the filesystem call then fails
    CHECK(ctx.resolve("gone/../x.txt") == h.dir.path() / "gone/../x.txt");
}
