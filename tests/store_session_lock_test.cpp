#include "lol/store/db.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/tools/fs.hpp"

#include "support/platform.hpp"
#include "support/store_fakes.hpp"
#if defined(__linux__)
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::FakeClock;
using lol::store::test::TempDir;
using lol::store::test::write_file;

TEST_CASE("session lock: a second taker is refused with the holder's pid", "[store]") {
    const TempDir dir;
    auto first = SessionLock::acquire(dir.path() / "locks", 1);
    REQUIRE(first);
    auto second = SessionLock::acquire(dir.path() / "locks", 1);
    REQUIRE_FALSE(second);
    CHECK(second.error().code == Code::locked);
    CHECK(second.error().message == std::format("session 1 is live in pid {}", ::getpid()));
    CHECK(SessionLock::acquire(dir.path() / "locks", 2)); // other sessions are free
}

TEST_CASE("session lock: an unwritable locks dir is an io error", "[store]") {
    const TempDir dir;
    lol::store::test::write_file(dir.path() / "locks", "a file, not a dir");
    auto lock = SessionLock::acquire(dir.path() / "locks", 1);
    REQUIRE_FALSE(lock);
    CHECK(lock.error().code == Code::io);
}

TEST_CASE("session lock: release removes the file and frees the session", "[store]") {
    const TempDir dir;
    std::filesystem::path file;
    {
        auto lock = SessionLock::acquire(dir.path() / "locks", 3).value();
        file = lock.path();
        CHECK(std::filesystem::exists(file));
        auto moved = std::move(lock);
        CHECK(std::filesystem::exists(file));
    }
    CHECK_FALSE(std::filesystem::exists(file));
    CHECK(SessionLock::acquire(dir.path() / "locks", 3));
}

TEST_CASE("session lock: a holder killed with -9 leaves a file but no lock",
          "[store][concurrency]") {
    TempDir dir;
    std::array<int, 2> ready{};
    REQUIRE(::pipe(ready.data()) == 0);
    Child holder([&] {
        auto lock = SessionLock::acquire(dir.path() / "locks", 9);
        const char ok = lock ? '1' : '0';
        if (::write(ready[1], &ok, 1) != 1) {
            return 1;
        }
        for (;;) {
            ::pause();
        }
        return 0;
    });
    char got = 0;
    REQUIRE(::read(ready[0], &got, 1) == 1);
    REQUIRE(got == '1');
    ::close(ready[0]);
    ::close(ready[1]);

    auto refused = SessionLock::acquire(dir.path() / "locks", 9);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message == std::format("session 9 is live in pid {}", holder.pid()));

    holder.kill(SIGKILL);
    holder.wait();
    CHECK(std::filesystem::exists(dir.path() / "locks" / "9.lock"));
    CHECK(SessionLock::acquire(dir.path() / "locks", 9));
}

TEST_CASE("session lock: held sees a live holder and nothing else", "[store]") {
    const TempDir dir;
    CHECK_FALSE(SessionLock::held(dir.path() / "locks", 7)); // no locks dir, no file
    {
        auto lock = SessionLock::acquire(dir.path() / "locks", 7).value();
        CHECK(SessionLock::held(dir.path() / "locks", 7));
        CHECK_FALSE(SessionLock::held(dir.path() / "locks", 8));
        CHECK(SessionLock::held(dir.path() / "locks", 7)); // probing takes nothing
    }
    CHECK_FALSE(SessionLock::held(dir.path() / "locks", 7));
    CHECK(SessionLock::acquire(dir.path() / "locks", 7)); // the probe left it free
}

TEST_CASE("session lock: a file that cannot be opened counts as held", "[store]") {
    if (::geteuid() == 0) {
        SKIP("root opens a mode-000 file");
    }
    const TempDir dir;
    const auto locks = dir.path() / "locks";
    std::filesystem::create_directories(locks);
    const auto path = locks / "7.lock";
    {
        std::ofstream(path) << "1 1\n";
    }
    std::filesystem::permissions(path, std::filesystem::perms::none);
    CHECK(SessionLock::held(locks, 7)); // EACCES is a doubt, and a doubt keeps the session
    std::filesystem::permissions(
        path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
}

namespace {

// How often this process has `file` open.
int times_open(const std::filesystem::path& file) {
    return static_cast<int>(std::ranges::count(lol::test::open_files(::getpid()), file));
}

} // namespace

TEST_CASE("session lock: a probe that falls asleep with the lock is outlasted",
          "[store][concurrency]") {
    const TempDir dir;
    const auto file = std::filesystem::canonical(dir.path()) / "locks" / "1.lock";
    lol::store::test::write_file(file, "0 0\n");
    lol::tools::UniqueFd probe(::open(file.c_str(), O_RDONLY | O_CLOEXEC));
    REQUIRE(probe.get() >= 0);
    REQUIRE(::flock(probe.get(), LOCK_SH | LOCK_NB) == 0);
    std::atomic<bool> back = false;
    std::atomic<bool> waited = false;
    std::jthread wakes([&, taker = lol::test::this_thread()] {
        // Seen with the file open and asleep: it met the lock and waits to try again.
        while (!back && !waited) {
            waited = times_open(file) == 2 && lol::test::asleep(taker);
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{200}); // a holder gets 50
        probe = lol::tools::UniqueFd{};
    });
    const auto taken = SessionLock::acquire(file.parent_path(), 1);
    back = true;
    wakes.join();
    INFO((taken ? std::string{} : taken.error().message));
    CHECK(taken);
    CHECK(waited);
}

TEST_CASE("session lock: a probe that never lets go does not make a session look live",
          "[store][slow]") { // 5 s: as long as a probe is waited for
    const TempDir dir;
    const auto locks = dir.path() / "locks";
    lol::store::test::write_file(locks / "1.lock", "0 0\n");
    const lol::tools::UniqueFd probe(::open((locks / "1.lock").c_str(), O_RDONLY | O_CLOEXEC));
    REQUIRE(probe.get() >= 0);
    REQUIRE(::flock(probe.get(), LOCK_SH | LOCK_NB) == 0);
    const auto taken = SessionLock::acquire(locks, 1);
    REQUIRE_FALSE(taken);
    CHECK(taken.error().code == Code::io); // a holder's is Code::locked
    CHECK(taken.error().message.contains("another lol has been looking at it"));
}

TEST_CASE("session lock: another lol's probe never makes a free session look live",
          "[store][concurrency]") {
    const TempDir dir;
    const auto locks = dir.path() / "locks";
    { // the file exists, as after any earlier window
        auto made = SessionLock::acquire(locks, 1);
        REQUIRE(made);
    }
    std::ofstream(locks / "1.lock") << "0 0\n";
    // Another lol probes the session without a pause (retention, /resume's list).
    const Child prober([&] {
        for (;;) {
            (void)SessionLock::held(locks, 1);
        }
        return 0;
    });
    for (int i = 0; i < 300; ++i) {
        auto taken = SessionLock::acquire(locks, 1);
        INFO(i << ": " << (taken ? std::string{} : taken.error().message));
        REQUIRE(taken);
        std::ofstream(locks / "1.lock") << "0 0\n"; // its release unlinked it
    }
}

TEST_CASE("session lock: the sessions held are found by their lock files", "[store]") {
    const TempDir dir;
    const auto locks = dir.path() / "locks";
    CHECK(SessionLock::all_held(locks).value().empty()); // no locks dir yet
    const auto ten = SessionLock::acquire(locks, 10);
    const auto two = SessionLock::acquire(locks, 2);
    REQUIRE(ten);
    REQUIRE(two);
    {
        const auto over = SessionLock::acquire(locks, 5);
        REQUIRE(over);
    }
    write_file(locks / "3.lock", "123 456\n"); // of a lol that was killed
    write_file(locks / "notes.txt", "");
    write_file(locks / "4x.lock", "");
    CHECK(SessionLock::all_held(locks).value() == std::vector<std::int64_t>{2, 10});

    // lol.db says which of them it has.
    auto db = Db::open(dir.path() / "lol.db").value();
    REQUIRE(sessions::create(db, {.cwd = "/a"}, FakeClock{}.at()));
    REQUIRE(sessions::create(db, {.cwd = "/b"}, FakeClock{}.at()));
    const auto held = sessions::held(db, locks).value();
    REQUIRE(held.size() == 1);
    CHECK(held.front().cwd == "/b");

    // A directory that cannot be read is a doubt, never "none".
    if (::geteuid() != 0) {
        std::filesystem::permissions(locks, std::filesystem::perms::none);
        CHECK_FALSE(SessionLock::all_held(locks));
        CHECK_FALSE(sessions::held(db, locks));
        std::filesystem::permissions(locks, std::filesystem::perms::owner_all);
    }
}

TEST_CASE("session lock: a file system without locks is named, with the way out",
          "[store][linux]") {
#if !defined(__linux__)
    SKIP("macOS has no seccomp: nothing makes the call fail");
#else
    const TempDir dir;
    const auto locks = dir.path() / ".lol" / "locks";
    Child sandboxed([&] {
        std::array<sock_filter, 4> filter{
            sock_filter BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
            sock_filter BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_flock, 0, 1),
            sock_filter BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOLCK),
            sock_filter BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)};
        const sock_fprog program{.len = filter.size(), .filter = filter.data()};
        if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
            ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
            return 0; // this kernel has no such sandbox
        }
        const auto lock = SessionLock::acquire(locks, 1);
        return !lock && lock.error().code == Code::io &&
                       lock.error().message.contains("no file locks") &&
                       lock.error().fix.contains(
                           std::format("mv '{}'", locks.parent_path().string()))
                   ? 0
                   : 1;
    });
    CHECK(sandboxed.wait() == 0);
#endif
}
