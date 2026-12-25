// What a crashed lol left running is ended at the next start: real process groups, each led by a
// child of this test.
#include "lol/app/reaper.hpp"
#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"

#include "support/store_fakes.hpp"
#include <sys/types.h>
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <functional>
#include <string_view>
#include <thread>
#include <utility>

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
