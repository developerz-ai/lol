#include "lol/tools/fs.hpp"
#include "lol/tools/state.hpp"

#include "support/tools_fakes.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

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

TEST_CASE("write_atomic writes through a symlink and in place for hard links", "[tools][fs]") {
    lol::test::TempDir dir;
    const auto target = put(dir, "real.txt", "a");
    std::filesystem::create_symlink(target, dir / "link.txt");
    REQUIRE(write_atomic(dir / "link.txt", "via link"));
    CHECK(std::filesystem::is_symlink(dir / "link.txt"));
    CHECK(slurp(dir, "real.txt") == "via link");

    std::filesystem::create_hard_link(target, dir / "hard.txt");
    REQUIRE(write_atomic(dir / "hard.txt", "shared"));
    CHECK(slurp(dir, "real.txt") == "shared");
}

TEST_CASE("write_atomic fails with a named error in a missing directory", "[tools][fs]") {
    lol::test::TempDir dir;
    auto r = write_atomic(dir / "no" / "such" / "f.txt", "x");
    REQUIRE_FALSE(r);
    CHECK(r.error().find("create failed") != std::string::npos);
}

TEST_CASE("mmap views a file; empty files and missing files", "[tools][fs]") {
    lol::test::TempDir dir;
    auto m = MappedFile::open(put(dir, "a", "hello"));
    REQUIRE(m);
    CHECK(m->view() == "hello");
    auto e = MappedFile::open(put(dir, "empty", ""));
    REQUIRE(e);
    CHECK(e->view().empty());
    CHECK_FALSE(MappedFile::open(dir / "missing"));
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
