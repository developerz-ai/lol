#include "lol/store/session_lock.hpp"

#include "support/store_fakes.hpp"
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::TempDir;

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

TEST_CASE("session lock: a probe that falls asleep with the lock does not make a session look live",
          "[store][concurrency]") {
    using std::chrono::steady_clock;
    const TempDir dir;
    const auto locks = dir.path() / "locks";
    lol::store::test::write_file(locks / "1.lock", "0 0\n");
    // Again when this thread was the one asleep, and the probe gone before it asked.
    for (bool waited = false; !waited;) {
        const int probe = ::open((locks / "1.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        REQUIRE(probe >= 0);
        REQUIRE(::flock(probe, LOCK_SH | LOCK_NB) == 0);
        std::atomic<bool> asks = false;
        const std::jthread wakes([&asks, probe] { // long after a holder would be given up on
            asks.wait(false);
            std::this_thread::sleep_for(std::chrono::milliseconds{200});
            ::close(probe);
        });
        const auto start = steady_clock::now();
        asks = true;
        asks.notify_one();
        const auto taken = SessionLock::acquire(locks, 1);
        waited = steady_clock::now() - start >= std::chrono::milliseconds{100};
        INFO((taken ? std::string{} : taken.error().message));
        REQUIRE(taken);
    }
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
