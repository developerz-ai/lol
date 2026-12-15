#include "lol/store/process.hpp"
#include "lol/store/procs.hpp"

#include "support/store_fakes.hpp"

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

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

    const auto found = procs::orphans(db).value();
    REQUIRE(found.size() == 1);
    CHECK(found[0].id == orphan);
    CHECK(found[0].cmd == "npm test");
    CHECK(found[0].child == child);

    // The dead-child record was settled on the way; the live owner's record stays.
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 2);
    REQUIRE(procs::forget(db, orphan));
    CHECK(procs::orphans(db).value().empty());
    REQUIRE(procs::forget(db, mine));
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM procs").getInt() == 0);
}
