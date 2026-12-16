#include "lol/app/shell.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <expected>
#include <string>

namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace {

using ShellRun = std::expected<lol::agent::ShellResult, std::string>;

asio::awaitable<ShellRun> run_then_flag(lol::app::ProcessShell* shell, std::atomic<bool>* done) {
    auto result = co_await shell->run("sleep 0.5; echo ok", {});
    *done = true;
    co_return result;
}

// Ticks every 20 ms on the caller's executor until `done`.
asio::awaitable<void> tick(const std::atomic<bool>* done, std::atomic<int>* ticks) {
    asio::steady_timer timer{co_await asio::this_coro::executor};
    while (!*done) {
        timer.expires_after(20ms);
        co_await timer.async_wait(asio::use_awaitable);
        ++*ticks;
    }
}

} // namespace

TEST_CASE("shell: a running command never blocks the caller's executor", "[app]") {
    asio::io_context io; // one thread: the agent strand stand-in
    asio::thread_pool blocking{1};
    lol::app::ProcessShell shell{blocking.get_executor()};

    std::atomic<bool> done{false};
    std::atomic<int> ticks{0};
    auto result = asio::co_spawn(io, run_then_flag(&shell, &done), asio::use_future);
    asio::co_spawn(io, tick(&done, &ticks), asio::detached);
    io.run();
    blocking.join();

    const auto ran = result.get();
    REQUIRE(ran.has_value());
    CHECK(ran->exit_code == 0);
    CHECK(ran->output == "ok\n");
    CHECK(ticks >= 10); // 500 ms at 20 ms per tick; a blocked io thread ticks at most once
}
