// What a crashed lol left running is ended at the next start: real process groups, each led by a
// child of this test.
#include "lol/app/reaper.hpp"
#include "lol/os/fd.hpp"
#include "lol/os/process.hpp"
#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"

#include "support/store_fakes.hpp"
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <functional>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol;
using namespace std::chrono_literals;
using store::test::Child;
using store::test::TempDir;

namespace {

// Leads a group in which SIGTERM ends nothing by itself, then runs `body`.
std::function<int()> leads(std::function<int(const sigset_t& term)> body) {
    return [body = std::move(body)] {
        sigset_t term{};
        sigemptyset(&term); // macros on macOS: no `::`
        sigaddset(&term, SIGTERM);
        ::pthread_sigmask(SIG_BLOCK, &term, nullptr);
        ::setpgid(0, 0); // last: the test waits for it
        return body(term);
    };
}

// A row of a lol that is dead.
void left_by_a_dead_lol(store::Db& db, const Child& leader, std::string_view cmd) {
    const auto pid = leader.pid();
    while (::getpgid(pid) != pid) {
        std::this_thread::yield();
    }
    const store::ProcessId child{.pid = pid, .start = store::start_time(pid).value_or(0)};
    const store::ProcessId owner_gone{.pid = 0x3ffffffe, .start = 1}; // above pid_max
    REQUIRE(
        store::procs::record(db, owner_gone, pid, child, cmd, std::chrono::system_clock::now()));
}

int until_told(const sigset_t& term) {
    int got = 0;
    return ::sigwait(&term, &got);
}

// It has ended, and nobody waited for it.
void until_a_zombie(const Child& child) {
    siginfo_t info{};
    REQUIRE(::waitid(P_PID, static_cast<id_t>(child.pid()), &info, WEXITED | WNOWAIT) == 0);
}

} // namespace

TEST_CASE("reaper: every group left behind is told to end at once, and has the grace beside the "
          "others",
          "[app][concurrency]") {
    const TempDir dir;
    auto db = store::Db::open(dir.path() / "lol.db").value();
    std::array<int, 2> told{};
    REQUIRE(::pipe(told.data()) == 0);
    // Failure first: one after the other, this one had its whole grace and the kill before the
    // next was told anything. With ten that ignore SIGTERM the start took over 20 s.
    Child first(leads([fd = told[0]](const sigset_t&) {
        char byte = 0;
        return ::read(fd, &byte, 1) == 1 ? 0 : 1;
    }));
    Child second(leads([fd = told[1]](const sigset_t& term) {
        int got = 0;
        return ::sigwait(&term, &got) == 0 && ::write(fd, "x", 1) == 1 ? 0 : 1;
    }));
    ::close(told[0]);
    ::close(told[1]);
    left_by_a_dead_lol(db, first, "npm run dev");
    left_by_a_dead_lol(db, second, "docker compose up");
    int first_ended = -1;
    int second_ended = -1;
    {
        // A child that ended is of its group until it is waited for.
        const std::jthread waits([&] { first_ended = first.wait(); });
        const std::jthread waits_too([&] { second_ended = second.wait(); });
        CHECK(app::reap_orphans(db, 10s).has_value());
    }
    CHECK(first_ended == 0); // by itself, no kill: its grace ran while the second was told
    CHECK(second_ended == 0);
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}

TEST_CASE("reaper: a group that ignores SIGTERM is killed, and its row goes",
          "[app][concurrency]") {
    const TempDir dir;
    auto db = store::Db::open(dir.path() / "lol.db").value();
    Child deaf(leads([](const sigset_t&) {
        for (;;) {
            ::pause();
        }
        return 0;
    }));
    left_by_a_dead_lol(db, deaf, "make watch");
    int ended = 0;
    {
        const std::jthread waits([&] { ended = deaf.wait(); });
        CHECK(app::reap_orphans(db, 1ms).has_value());
    }
    CHECK(ended != 0);
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}

TEST_CASE("reaper: a group of zombies alone holds up no start, and its row goes",
          "[app][concurrency]") {
    // Failure first: in a container whose first process waits for no orphan, every start waited the
    // whole grace and a second more for them, and kept the row for the next.
    const TempDir dir;
    auto db = store::Db::open(dir.path() / "lol.db").value();
    std::optional<Child> leader; // not waited for before the end of the test
    auto grace = 10'000ms;
    SECTION("dead before the start") {
        leader.emplace(leads(until_told));
        left_by_a_dead_lol(db, *leader, "npm run dev");
        leader->kill(SIGTERM);
        until_a_zombie(*leader);
    }
    SECTION("ended by its SIGTERM") {
        leader.emplace(leads(until_told));
        left_by_a_dead_lol(db, *leader, "npm run dev");
    }
    SECTION("ended by its SIGKILL") {
        grace = 1ms;
        leader.emplace(leads([](const sigset_t&) { return ::pause(); }));
        left_by_a_dead_lol(db, *leader, "make watch");
    }
    const auto began = std::chrono::steady_clock::now();
    CHECK(app::reap_orphans(db, grace).has_value());
    CHECK(std::chrono::steady_clock::now() - began < 5s);
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}

TEST_CASE("reaper: a group whose leader is a zombie is ended while a member of it runs",
          "[app][concurrency]") {
    const TempDir dir;
    auto db = store::Db::open(dir.path() / "lol.db").value();
    std::array<int, 2> ends{-1, -1};
    REQUIRE(os::pipe2(ends.data(), O_CLOEXEC) == 0);
    const os::Fd member_ended{ends[0]};
    os::Fd held{ends[1]}; // by the member alone, as long as it runs
    const Child leader(leads([](const sigset_t& term) {
        if (::fork() == 0) {
            ::alarm(60); // should nobody end it
            for (;;) {
                ::pause();
            }
        }
        return until_told(term);
    }));
    held.reset();
    left_by_a_dead_lol(db, leader, "npm run dev");
    leader.kill(SIGTERM);
    until_a_zombie(leader);
    CHECK(app::running_after({leader.pid()}, 1ms) == std::vector{leader.pid()});
    CHECK(app::reap_orphans(db, 1ms).has_value());
    pollfd ended{.fd = member_ended.get(), .events = POLLIN, .revents = 0};
    CHECK(::poll(&ended, 1, 5000) == 1);
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}

TEST_CASE("reaper: what a command ran in a group of its own is ended, its leader long gone",
          "[app][concurrency]") {
    // lol and its guard were killed at once (`killall -9 lol`): a `timeout 600 npm test` ran on,
    // and the next start forgot its row, as nobody was in the group it names.
    const TempDir dir;
    auto db = store::Db::open(dir.path() / "lol.db").value();
    std::array<int, 2> ends{-1, -1};
    REQUIRE(os::pipe2(ends.data(), O_CLOEXEC) == 0);
    const os::Fd member_ended{ends[0]};
    os::Fd held{ends[1]}; // by the member alone, as long as it runs
    const Child leader([&held] {
        ::setsid();
        (void)::signal(SIGTERM, SIG_DFL); // Catch2's would tell of a red test
        const pid_t member = ::fork();
        ::setpgid(member, member); // in both, whichever runs first
        if (member == 0) {
            ::alarm(60); // should nobody end it
            for (;;) {
                ::pause();
            }
        }
        held.reset();
        return ::pause();
    });
    held.reset();
    left_by_a_dead_lol(db, leader, "bash");
    while (os::session_of(leader.pid()).size() < 2) {
        std::this_thread::sleep_for(1ms);
    }
    leader.kill(SIGKILL);
    until_a_zombie(leader);
    CHECK(app::reap_orphans(db, 10s).has_value());
    pollfd ended{.fd = member_ended.get(), .events = POLLIN, .revents = 0};
    CHECK(::poll(&ended, 1, 5000) == 1);
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}

TEST_CASE("reaper: what a command starts as it is asked to end is ended, too",
          "[app][concurrency]") {
    // Failure first: the groups were looked up once, before the SIGTERM, so a helper that its
    // handler made ran on, and the row that would have led a next start to it was forgotten.
    const TempDir dir;
    auto db = store::Db::open(dir.path() / "lol.db").value();
    std::array<int, 2> ends{-1, -1};
    REQUIRE(os::pipe2(ends.data(), O_CLOEXEC) == 0);
    const os::Fd helper_ended{ends[0]};
    os::Fd held{ends[1]};
    const Child leader([&held] {
        ::setsid();
        sigset_t term{};
        sigemptyset(&term);
        sigaddset(&term, SIGTERM);
        ::pthread_sigmask(SIG_BLOCK, &term, nullptr);
        (void)!::write(held.get(), "r", 1); // ready: from here on a SIGTERM waits for sigwait
        int signal = 0;
        ::sigwait(&term, &signal);
        const pid_t helper = ::fork();
        ::setpgid(helper, helper); // in both, whichever runs first
        if (helper == 0) {
            ::alarm(60); // should nobody end it
            (void)!::write(held.get(), "x", 1);
            for (;;) { // TERM stays blocked: it takes a SIGKILL
                ::pause();
            }
        }
        return 0;
    });
    held.reset();
    char word = 0;
    REQUIRE(::read(helper_ended.get(), &word, 1) == 1);
    left_by_a_dead_lol(db, leader, "make watch");
    CHECK(app::reap_orphans(db, 2s).has_value());
    CHECK(::read(helper_ended.get(), &word, 1) == 1); // it was made
    pollfd ended{.fd = helper_ended.get(), .events = POLLIN, .revents = 0};
    CHECK(::poll(&ended, 1, 5000) == 1);
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}
