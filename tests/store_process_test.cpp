#include "lol/os/process.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"

#include "support/store_fakes.hpp"
#include <sys/wait.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <format>
#include <string>
#include <thread>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::FakeClock;
using lol::store::test::TempDir;

TEST_CASE("process: a pid that does not exist is dead", "[store]") {
    CHECK_FALSE(start_time(0));
    CHECK_FALSE(start_time(-1));
    CHECK_FALSE(alive({.pid = 0x3fffffff, .start = 0}));
}

TEST_CASE("process: this process is alive; a wrong start time means a reused pid", "[store]") {
    const ProcessId me = self();
    CHECK(me.start > 0);
    CHECK(alive(me));
    CHECK_FALSE(alive({.pid = me.pid, .start = me.start + 1}));
    CHECK_FALSE(hostname().empty());
}

TEST_CASE("process: a zombie counts as dead", "[store]") {
    Child child([] { return 0; });
    // Not reaped yet: the pid exists as a zombie until wait().
    for (int i = 0; i < 200 && start_time(child.pid()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK_FALSE(start_time(child.pid()));
    CHECK(child.wait() == 0);
}

TEST_CASE("process: boot time is read past many CPUs' lines, and unknown is not the epoch",
          "[store][linux]") {
#if !defined(__linux__)
    SKIP("macOS asks sysctl for the boot time: there is no file to read past anything");
#else
    const TempDir dir;
    const auto stat = dir.path() / "stat";
    std::string text = "cpu  1 2 3 4 5 6 7 0 0 0\n";
    for (int cpu = 0; text.size() < std::size_t{200} * 1024; ++cpu) {
        text += std::format("cpu{} 123456789 0 123456789 987654321 1234 0 5678 0 0 0\n", cpu);
    }
    lol::store::test::write_file(stat, text + "intr 1 2 3\nctxt 42\nbtime 1766300000\n");
    CHECK(boot_time(stat) == TimePoint{std::chrono::seconds{1766300000}});

    lol::store::test::write_file(stat, text);
    CHECK_FALSE(boot_time(stat).has_value());
    CHECK_FALSE(boot_time(dir.path() / "missing").has_value());
    CHECK(boot_time().has_value()); // this machine's
#endif
}

TEST_CASE("procs: orphans are records whose owner died while the child lives",
          "[store][concurrency]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    const Child live_child([] {
        for (;;) {
            ::pause();
        }
        return 0;
    });
    const ProcessId child{.pid = live_child.pid(),
                          .start = start_time(live_child.pid()).value_or(0)};
    REQUIRE(child.start != 0);
    const ProcessId owner_gone{.pid = 0x3ffffffe, .start = 1}; // above pid_max: never alive

    const auto mine = procs::record(db, self(), child.pid, child, "dev server", clock.at()).value();
    const auto orphan =
        procs::record(db, owner_gone, child.pid, child, "npm test", clock.at()).value();
    REQUIRE(procs::record(
        db, owner_gone, 0x3ffffffd, {.pid = 0x3ffffffd, .start = 1}, "gone", clock.at()));

    const auto found = procs::orphans(db, clock.at() - std::chrono::hours{1}).value();
    REQUIRE(found.size() == 1);
    CHECK(found[0].id == orphan);
    CHECK(found[0].cmd == "npm test");
    CHECK(found[0].child == child);

    // The dead-child record was settled on the way; the live owner's record stays.
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 2);
    REQUIRE(procs::forget(db, orphan));
    CHECK(procs::orphans(db, clock.at() - std::chrono::hours{1}).value().empty());
    REQUIRE(procs::forget(db, mine));
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}

TEST_CASE("procs: a group whose leader exited still counts while a member runs",
          "[store][concurrency]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    std::array<int, 2> go{};
    REQUIRE(::pipe(go.data()) == 0);
    // The leader starts its own group, forks a member that outlives it, then exits on cue.
    Child leader([&] {
        ::close(go[1]);
        ::setpgid(0, 0);
        if (::fork() == 0) {
            for (;;) {
                ::pause();
            }
        }
        char byte = 0;
        return ::read(go[0], &byte, 1) == 1 ? 0 : 1;
    });
    ::close(go[0]);
    const pid_t pgid = leader.pid();

    struct KillGroup {
        pid_t pgid;

        explicit KillGroup(pid_t group) : pgid(group) {}

        KillGroup(const KillGroup&) = delete;
        KillGroup& operator=(const KillGroup&) = delete;
        KillGroup(KillGroup&&) = delete;
        KillGroup& operator=(KillGroup&&) = delete;

        ~KillGroup() { ::kill(-pgid, SIGKILL); }
    } const reap{pgid};

    const ProcessId child{.pid = pgid, .start = start_time(pgid).value_or(0)};
    REQUIRE(child.start != 0);
    while (::getpgid(pgid) != pgid) { // until the leader's setpgid ran
        std::this_thread::yield();
    }
    REQUIRE(::write(go[1], "x", 1) == 1);
    ::close(go[1]);
    REQUIRE(leader.wait() == 0);
    REQUIRE(!alive(child)); // the leader is gone; only its group member runs

    const ProcessId owner_gone{.pid = 0x3ffffffe, .start = 1};
    const auto id = procs::record(db, owner_gone, pgid, child, "npm run dev", clock.at()).value();
    const auto found = procs::orphans(db, clock.at() - std::chrono::hours{1}).value();
    REQUIRE(found.size() == 1);
    CHECK(found[0].id == id);
    CHECK(found[0].pgid == pgid);
}

TEST_CASE("procs: a group of zombies alone is settled, whoever should have waited for them",
          "[store][concurrency]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    const Child leader([] { // waits to be killed, as the leader of its own group
        ::setpgid(0, 0);
        return ::pause();
    });
    const pid_t pgid = leader.pid();
    while (::getpgid(pgid) != pgid) {
        std::this_thread::yield();
    }
    const ProcessId child{.pid = pgid, .start = start_time(pgid).value_or(0)};
    REQUIRE(child.start != 0);
    const ProcessId owner_gone{.pid = 0x3ffffffe, .start = 1};
    REQUIRE(procs::record(db, owner_gone, pgid, child, "npm run dev", clock.at()));
    CHECK(procs::orphans(db, clock.at() - std::chrono::hours{1}).value().size() == 1);

    leader.kill(SIGKILL);
    siginfo_t info{};
    REQUIRE(::waitid(P_PID, static_cast<id_t>(pgid), &info, WEXITED | WNOWAIT) == 0);
    CHECK(procs::orphans(db, clock.at() - std::chrono::hours{1}).value().empty());
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}

namespace {

// A process that leads its own group and waits to be killed.
int lead_group() {
    ::setpgid(0, 0);
    for (;;) {
        ::pause();
    }
    return 0;
}

} // namespace

TEST_CASE("procs: a row whose group might be someone else's is settled, never reaped",
          "[store][concurrency]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    const Child leader(lead_group);
    while (::getpgid(leader.pid()) != leader.pid()) {
        std::this_thread::yield();
    }
    const pid_t pgid = leader.pid();
    const auto started = start_time(pgid);
    REQUIRE(started.has_value());
    const auto start = started.value_or(0);
    const ProcessId owner_gone{.pid = 0x3ffffffe, .start = 1};
    const auto booted = clock.at() - std::chrono::hours{1};

    SECTION("the leader has another start time: the pid was reused") {
        REQUIRE(procs::record(
            db, owner_gone, pgid, {.pid = pgid, .start = start + 1}, "old", clock.at()));
    }
    SECTION("the row is older than this boot") {
        REQUIRE(procs::record(db,
                              owner_gone,
                              pgid,
                              {.pid = pgid, .start = start},
                              "before reboot",
                              booted - std::chrono::minutes{1}));
    }
    SECTION("the recorded start is unknown") {
        REQUIRE(procs::record(db, owner_gone, pgid, {.pid = pgid, .start = 0}, "?", clock.at()));
    }
    CHECK(procs::orphans(db, booted).value().empty());
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
    CHECK(alive({.pid = pgid, .start = start}));
}

TEST_CASE("procs: a group lol may not signal is not lol's", "[store][concurrency]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    if (::geteuid() == 0) {
        SKIP("root may signal any group");
    }
    // A live group led by a process of another user (root's daemons): kill() answers EPERM.
    pid_t pgid = 0;
    for (const auto& [pid, process] : lol::os::processes()) {
        if (pid > 1 && process.pgrp == pid && ::kill(-pid, 0) != 0 && errno == EPERM) {
            pgid = pid;
            break;
        }
    }
    if (pgid == 0) {
        SKIP("no group of another user here");
    }
    const auto start = start_time(pgid).value_or(0);
    REQUIRE(start != 0);
    const ProcessId owner_gone{.pid = 0x3ffffffe, .start = 1};
    REQUIRE(procs::record(
        db, owner_gone, pgid, {.pid = pgid, .start = start}, "someone's daemon", clock.at()));
    CHECK(procs::orphans(db, clock.at() - std::chrono::hours{1}).value().empty());
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}
