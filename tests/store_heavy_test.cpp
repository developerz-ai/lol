#include "lol/store/heavy.hpp"

#include "support/store_fakes.hpp"

#include <SQLiteCpp/Database.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <thread>

using namespace lol::store;
using lol::store::test::Child;
using lol::store::test::FakeClock;
using lol::store::test::TempDir;

namespace {

constexpr std::uint64_t kGiB = 1024ULL * 1024ULL * 1024ULL;

heavy::Request req(std::string cmd) {
    return heavy::Request{.repo = "/r", .cmd = std::move(cmd)};
}

} // namespace

TEST_CASE("heavy: slots = max(1, min(cores / 4, (RAM_GB - 4) / 8))", "[store]") {
    CHECK(heavy::slots_for(0, 0) == 1);
    CHECK(heavy::slots_for(2, 2 * kGiB) == 1);
    CHECK(heavy::slots_for(8, 23 * kGiB) == 2);
    CHECK(heavy::slots_for(16, 64 * kGiB) == 4);
    CHECK(heavy::slots_for(64, 20 * kGiB) == 2);
    CHECK(heavy::slots_for(4, 256 * kGiB) == 1);
    CHECK(heavy::machine_slots() >= 1);
}

TEST_CASE("heavy: small slots = max(2, min(cores / 2, (RAM_GB - 4) / 2))", "[store]") {
    CHECK(heavy::small_slots_for(0, 0) == 2);
    CHECK(heavy::small_slots_for(8, 32 * kGiB) == 4);
    CHECK(heavy::small_slots_for(16, 12 * kGiB) == 4);
    CHECK(heavy::small_slots_for(32, 128 * kGiB) == 16);
    CHECK(heavy::machine_small_slots() >= heavy::machine_slots());
}

TEST_CASE("heavy: the small pool never waits for a gate, nor a gate for it", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    auto gate = heavy::Ticket::enqueue(db, req("bin/check"), 1, clock.at()).value();
    auto held = gate.try_take(clock.at()).value();
    REQUIRE(held);
    auto queued_gate = heavy::Ticket::enqueue(db, req("make"), 1, clock.at()).value();
    auto small =
        heavy::Request{.repo = "/r", .cmd = "pytest a.py", .pool = std::string(heavy::kSmallPool)};
    auto test = heavy::Ticket::enqueue(db, small, 2, clock.at()).value();
    CHECK(test.ahead().value() == 0);    // the queued gate is in the other pool
    CHECK_FALSE(test.held_by().value()); // and so is the one that runs
    const auto before = queued_gate.held_by().value();
    CHECK(before.transform([](const auto& holder) { return holder.cmd; }) == "bin/check");
    auto ran = test.try_take(clock.at()).value();
    CHECK(ran);
    CHECK_FALSE(queued_gate.try_take(clock.at()).value()); // still one gate at a time
    CHECK(heavy::holders(db).value().size() == 2);
}

TEST_CASE("heavy: a used ticket refuses a second take", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    auto ticket = heavy::Ticket::enqueue(db, req("bin/check"), 1, clock.at()).value();
    auto slot = ticket.try_take(clock.at()).value();
    REQUIRE(slot);
    CHECK(ticket.try_take(clock.at()).error().code == Code::invalid);
    CHECK(ticket.ahead().error().code == Code::invalid);
}

TEST_CASE("heavy: FIFO, slot count respected, release on scope exit", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    auto first = heavy::Ticket::enqueue(db, req("a"), 1, clock.at()).value();
    auto second = heavy::Ticket::enqueue(db, req("b"), 1, clock.at()).value();
    CHECK(second.ahead().value() == 1);
    // The later ticket may not jump the queue even though the slot is free.
    CHECK_FALSE(second.try_take(clock.at()).value());
    {
        auto slot = first.try_take(clock.at()).value();
        REQUIRE(slot);
        CHECK(heavy::holders(db).value().size() == 1);
        CHECK_FALSE(second.try_take(clock.at()).value());
    }
    CHECK(heavy::holders(db).value().empty());
    auto slot = second.try_take(clock.at()).value();
    REQUIRE(slot);
    CHECK(heavy::holders(db).value().at(0).cmd == "b");
}

TEST_CASE("heavy: an abandoned ticket leaves the queue", "[store]") {
    const TempDir dir;
    const FakeClock clock;
    auto db = Db::open(dir.path() / "lol.db").value();
    {
        auto gone = heavy::Ticket::enqueue(db, req("a"), 1, clock.at()).value();
    }
    auto next = heavy::Ticket::enqueue(db, req("b"), 1, clock.at()).value();
    CHECK(next.ahead().value() == 0);
    CHECK(next.try_take(clock.at()).value());
}

TEST_CASE("heavy: a killed holder's slot is freed by the next acquire", "[store][concurrency]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    std::array<int, 2> ready{};
    REQUIRE(::pipe(ready.data()) == 0);
    Child holder([&] {
        auto db = Db::open(path);
        if (!db) {
            return 1;
        }
        auto ticket = heavy::Ticket::enqueue(*db, req("held"), 1, system_now()());
        if (!ticket) {
            return 2;
        }
        auto slot = ticket->try_take(system_now()());
        if (!slot || !*slot) {
            return 2;
        }
        const char ok = '1';
        if (::write(ready[1], &ok, 1) != 1) {
            return 3;
        }
        for (;;) {
            ::pause(); // holds the slot until killed
        }
    });
    char got = 0;
    REQUIRE(::read(ready[0], &got, 1) == 1);
    ::close(ready[0]);
    ::close(ready[1]);

    auto db = Db::open(path).value();
    const FakeClock clock;
    auto ticket = heavy::Ticket::enqueue(db, req("mine"), 1, clock.at()).value();
    CHECK_FALSE(ticket.try_take(clock.at()).value()); // the live child holds the only slot

    holder.kill(SIGKILL);
    holder.wait();
    auto slot = ticket.try_take(clock.at()).value();
    REQUIRE(slot);
    const auto held = heavy::holders(db).value();
    REQUIRE(held.size() == 1);
    CHECK(held[0].cmd == "mine");
}

TEST_CASE("heavy: processes contending for 2 slots never run more than 2 at once",
          "[store][concurrency][slow]") {
    const TempDir dir;
    const auto path = dir.path() / "lol.db";
    REQUIRE(Db::open(path));
    constexpr int kSlots = 2;
    constexpr int kWorkers = 5;
    auto worker = [&] {
        auto db = Db::open(path);
        if (!db) {
            return 1;
        }
        for (int round = 0; round < 3; ++round) {
            auto ticket = heavy::Ticket::enqueue(*db, req("gate"), kSlots, system_now()());
            if (!ticket) {
                return 2;
            }
            for (;;) {
                auto slot = ticket->try_take(system_now()());
                if (!slot) {
                    return 3;
                }
                if (*slot) {
                    // Record the high-water mark while holding the slot.
                    auto held = heavy::holders(*db);
                    if (!held || held->size() > static_cast<std::size_t>(kSlots)) {
                        return 4;
                    }
                    if (!db->exec(std::format("INSERT INTO kv VALUES ('seen:{}:{}', '{}')",
                                              ::getpid(),
                                              round,
                                              held->size()))) {
                        return 5;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        return 0;
    };
    std::vector<std::unique_ptr<Child>> workers;
    workers.reserve(kWorkers);
    for (int i = 0; i < kWorkers; ++i) {
        workers.push_back(std::make_unique<Child>(worker));
    }
    for (auto& w : workers) {
        CHECK(w->wait() == 0);
    }
    auto db = Db::open(path).value();
    SQLite::Statement q(db.raw(), "SELECT COUNT(*), MAX(CAST(value AS INTEGER)) FROM kv");
    REQUIRE(q.executeStep());
    CHECK(q.getColumn(0).getInt() == kWorkers * 3);
    CHECK(q.getColumn(1).getInt() <= kSlots);
    CHECK(heavy::holders(db).value().empty());
}
