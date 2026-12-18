// offload() and Crew: blocking work on the pool, the caller resumed whatever the work did.

#include "lol/tools/workers.hpp"

#include "support/tools_fakes.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>

using namespace lol::tools;

namespace {

// The callers below are free coroutines: their state is their parameters, never a lambda's
// captures that could die before they resume.

boost::asio::awaitable<void> catch_throw(boost::asio::any_io_executor pool,
                                         std::optional<std::string>* caught) {
    try {
        (void)co_await offload(
            pool, [](std::stop_token) -> int { throw std::runtime_error("disk gone"); });
    } catch (const std::runtime_error& e) {
        *caught = e.what();
    }
}

struct Spinner {
    std::atomic<bool> started{false};
    std::atomic<bool> saw_stop{false};
    std::optional<int> result;
};

boost::asio::awaitable<void> spin_until_stopped(boost::asio::any_io_executor pool, Spinner* s) {
    s->result = co_await offload(pool, [s](std::stop_token stop) {
        s->started = true;
        while (!stop.stop_requested()) {
            std::this_thread::yield();
        }
        s->saw_stop = true;
        return 7; // a partial result: still handed back
    });
}

boost::asio::awaitable<void>
add_on_pool(boost::asio::any_io_executor pool, int i, std::atomic<int>* sum) {
    *sum += co_await offload(pool, [i](std::stop_token) { return i; });
}

} // namespace

TEST_CASE("offload: the result comes back to the caller", "[tools][workers][concurrency]") {
    boost::asio::io_context io;
    boost::asio::thread_pool pool(2);
    const auto caller = std::this_thread::get_id();
    std::thread::id ran_on;
    const auto got = lol::test::run(io, offload(pool.get_executor(), [&](std::stop_token) {
                                        ran_on = std::this_thread::get_id();
                                        return 42;
                                    }));
    CHECK(got == 42);
    CHECK(ran_on != caller);
}

TEST_CASE("offload: a throw on the pool reaches the caller, never hangs it",
          "[tools][workers][concurrency]") {
    boost::asio::io_context io;
    boost::asio::thread_pool pool(2);
    std::optional<std::string> caught;
    boost::asio::co_spawn(io, catch_throw(pool.get_executor(), &caught), boost::asio::detached);
    REQUIRE(lol::test::run_until(io, [&] { return caught.has_value(); }));
    CHECK(caught == "disk gone");
}

TEST_CASE("offload: cancelling the caller asks the work to stop and waits for it",
          "[tools][workers][concurrency]") {
    boost::asio::io_context io;
    boost::asio::thread_pool pool(2);
    boost::asio::cancellation_signal cancel;
    Spinner s;
    boost::asio::co_spawn(
        io,
        spin_until_stopped(pool.get_executor(), &s),
        boost::asio::bind_cancellation_slot(cancel.slot(), [](std::exception_ptr) {}));
    REQUIRE(lol::test::run_until(io, [&] { return s.started.load(); }));
    cancel.emit(boost::asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(io, [&] { return s.result.has_value(); }));
    CHECK(s.saw_stop);
    CHECK(s.result == 7);
}

TEST_CASE("offload: a caller on a multi-threaded executor, no strand",
          "[tools][workers][concurrency]") {
    boost::asio::thread_pool callers(4);
    boost::asio::thread_pool pool(2); // joined first: its last send touches the callers
    std::atomic<int> sum{0};
    for (int i = 0; i < 50; ++i) {
        boost::asio::co_spawn(
            callers, add_on_pool(pool.get_executor(), i, &sum), boost::asio::detached);
    }
    callers.join();
    CHECK(sum == 50 * 49 / 2);
}
