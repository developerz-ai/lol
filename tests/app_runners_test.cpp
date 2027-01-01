// The threads that run a context: all of them, or an error.
#include "lol/app/io_context.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <functional>
#include <system_error>
#include <thread>
#include <utility>

using lol::app::Runners;

TEST_CASE("runners: a thread the system refuses is an error, never a wait for the others",
          "[app][concurrency]") {
    // At the limit of processes lol hung at its start without a word: boost's thread_pool waits in
    // its constructor for the threads that it could make.
    boost::asio::io_context io;
    std::atomic<int> started = 0;
    const auto start = [&started](std::function<void()> run) {
        if (started == 3) {
            throw std::system_error(
                std::make_error_code(std::errc::resource_unavailable_try_again));
        }
        ++started;
        return std::jthread(std::move(run));
    };
    CHECK_THROWS_AS(Runners(io, 8, start), std::system_error);
    CHECK(started == 3);
}

TEST_CASE("runners: join does what is left, stop leaves it", "[app][concurrency]") {
    for (const bool stopped : {false, true}) {
        boost::asio::io_context io;
        std::atomic<int> ran = 0;
        const auto work = [&ran] { ++ran; };
        if (stopped) {
            Runners runners(io, 1);
            boost::asio::post(io, [&] {
                boost::asio::post(io, work);
                io.stop();
            });
            runners.stop();
            CHECK(ran == 0);
        } else {
            for (int i = 0; i < 100; ++i) {
                boost::asio::post(io, work);
            }
            Runners runners(io, 2);
            runners.join();
            CHECK(ran == 100);
        }
    }
}
