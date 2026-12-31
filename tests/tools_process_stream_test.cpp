// stream_command (output consumed as it comes, killed when the consumer has enough or after a
// silence) and run_command's stdin input.

#include "lol/tools/process.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <format>
#include <functional>
#include <future>
#include <string>
#include <string_view>
#include <utility>

using namespace lol::tools;
using std::chrono::milliseconds;

namespace {

SpawnSpec sh(std::string script) {
    return SpawnSpec{.argv = {"sh", "-c", std::move(script)},
                     .cwd = std::filesystem::current_path(),
                     .env = child_environment({})};
}

// Writes the lines 1 to 10 into `fifo`, one every `every`, then closes it: end of file for the
// reader. A free coroutine: its state is its parameters, never a lambda's captures.
boost::asio::awaitable<void> talk_into(lol::test::TalkPipe* fifo, milliseconds every) {
    boost::asio::steady_timer tick(co_await boost::asio::this_coro::executor);
    for (int i = 1; i <= 10; ++i) {
        CHECK(fifo->say(std::format("{}\n", i)));
        tick.expires_after(every);
        co_await tick.async_wait(boost::asio::use_awaitable);
    }
    fifo->close();
}

} // namespace

TEST_CASE("stream_command hands output over as it comes and ends with the exit",
          "[tools][process]") {
    boost::asio::io_context io;
    std::string got;
    const auto r = lol::test::run(io,
                                  stream_command(
                                      sh("printf 'a\\nb\\n'; echo err >&2; exit 4"),
                                      nullptr,
                                      [&got](std::string_view chunk) {
                                          got += chunk;
                                          return true;
                                      },
                                      milliseconds(5000)));
    REQUIRE(r);
    CHECK(got == "a\nb\n");
    CHECK(r->exit_code == 4);
    CHECK(r->err.shown() == "err\n");
    CHECK_FALSE(r->stopped);
    CHECK(zombie_children().empty());
}

TEST_CASE("stream_command kills the command once the consumer has enough", "[tools][process]") {
    boost::asio::io_context io;
    std::size_t seen = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto r = lol::test::run(io,
                                  stream_command(
                                      sh("yes line"), // never ends by itself
                                      nullptr,
                                      [&seen](std::string_view chunk) {
                                          seen += chunk.size();
                                          return seen < 100'000;
                                      },
                                      milliseconds(60'000)));
    REQUIRE(r);
    CHECK(r->stopped);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    CHECK(zombie_children().empty());
}

TEST_CASE("stream_command has no deadline, only a silence window; stderr alone is output too",
          "[tools][process]") {
    // Three children side by side. Two print, on stdout and on stderr (a helper that reports its
    // progress there: git's "Receiving objects"), a line every window/8 for 10 lines: each run
    // outlasts the window, no gap comes near it. The third prints once, then nothing ever again:
    // killed after its window. The test sets the pace through a fifo, not sleeps racing a loaded
    // machine.
    constexpr milliseconds kWindow(2000);
    const lol::test::TempDir t;
    boost::asio::io_context io;
    lol::test::TalkPipe out(t, "out");
    lol::test::TalkPipe err(t, "err");
    const lol::test::TalkPipe quiet(t, "quiet");
    boost::asio::co_spawn(io, talk_into(&out, kWindow / 8), boost::asio::detached);
    boost::asio::co_spawn(io, talk_into(&err, kWindow / 8), boost::asio::detached);
    std::string got;
    const auto stream = [&io](std::string script,
                              std::function<bool(std::string_view)> on_out,
                              milliseconds silence) {
        return boost::asio::co_spawn(
            io,
            stream_command(sh(std::move(script)), nullptr, std::move(on_out), silence),
            boost::asio::use_future);
    };
    const auto ignore = [](std::string_view) { return true; };
    const auto start = std::chrono::steady_clock::now();
    auto on_stdout = stream(
        "exec cat " + out.path(),
        [&got](std::string_view chunk) {
            got += chunk;
            return true;
        },
        kWindow);
    auto on_stderr = stream("exec cat " + err.path() + " >&2", ignore, kWindow);
    auto silent = stream("echo start; exec cat " + quiet.path(), ignore, milliseconds(300));
    io.run_for(std::chrono::seconds(60));                      // returns once all of it is done
    CHECK(std::chrono::steady_clock::now() - start > kWindow); // longer than the window, not killed
    // A child nobody killed is still running here: a get() on it would block for ever.
    for (const auto* each : {&on_stdout, &on_stderr, &silent}) {
        REQUIRE(each->wait_for(std::chrono::seconds(0)) == std::future_status::ready);
    }

    constexpr std::string_view kTen = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n";
    const auto talked = on_stdout.get();
    REQUIRE(talked);
    CHECK(talked->exit_code == 0);
    CHECK(got == kTen);
    const auto reported = on_stderr.get();
    REQUIRE(reported);
    CHECK(reported->exit_code == 0);
    CHECK(reported->err.shown() == kTen);
    const auto killed = silent.get(); // an error that says why
    REQUIRE_FALSE(killed);
    CHECK(killed.error().find("without output") != std::string::npos);
    CHECK(zombie_children().empty());
}

TEST_CASE("stream_command lets a silent helper work: a search of a big tree with no hit yet",
          "[tools][process]") {
    constexpr milliseconds kWindow(500);
    const lol::test::TempDir t;
    boost::asio::io_context io;
    std::string got;
    auto busy = boost::asio::co_spawn(
        io,
        stream_command(
            sh("while [ ! -e " + (t / "stop").string() + " ]; do :; done; echo found"),
            nullptr,
            [&got](std::string_view chunk) {
                got += chunk;
                return true;
            },
            kWindow),
        boost::asio::use_future);
    io.run_for(3 * kWindow);
    lol::test::put(t, "stop", "");
    io.run_for(std::chrono::seconds(60));
    REQUIRE(busy.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
    const auto r = busy.get();
    REQUIRE(r);
    CHECK(got == "found\n");
}

TEST_CASE("run_command feeds its input to stdin, then closes it", "[tools][process]") {
    boost::asio::io_context io;
    const auto r = lol::test::run(
        io, run_command(sh("tr a-z A-Z"), nullptr, 1024, milliseconds(5000), "abc\n"));
    REQUIRE(r);
    CHECK(r->out == "ABC\n");
    // a child that never reads its stdin still ends normally; lol ignores SIGPIPE process-wide
    // (app/startup.cpp), so the write that hits the closed pipe is an error code
    const lol::test::ScopedSignal sigpipe(SIGPIPE, SIG_IGN); // back on every exit
    REQUIRE(sigpipe.ok());
    const auto ignored = lol::test::run(
        io,
        run_command(sh("echo done"), nullptr, 1024, milliseconds(5000), std::string(1 << 20, 'x')));
    REQUIRE(ignored);
    CHECK(ignored->out == "done\n");
}
