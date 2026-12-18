// stream_command (output consumed as it comes, killed when the consumer has enough or after a
// silence) and run_command's stdin input.

#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <format>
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
boost::asio::awaitable<void> talk_into(UniqueFd* fifo, milliseconds every) {
    boost::asio::steady_timer tick(co_await boost::asio::this_coro::executor);
    for (int i = 1; i <= 10; ++i) {
        const auto line = std::format("{}\n", i);
        CHECK(::write(fifo->get(), line.data(), line.size()) == static_cast<ssize_t>(line.size()));
        tick.expires_after(every);
        co_await tick.async_wait(boost::asio::use_awaitable);
    }
    fifo->reset();
}

} // namespace

TEST_CASE("stream_command hands output over as it comes and ends with the exit",
          "[tools][process]") {
    boost::asio::io_context io;
    std::string got;
    const auto r = lol::test::run(io,
                                  stream_command(
                                      sh("printf 'a\\nb\\n'; echo err >&2; exit 4"),
                                      [&got](std::string_view chunk) {
                                          got += chunk;
                                          return true;
                                      },
                                      milliseconds(5000)));
    REQUIRE(r);
    CHECK(got == "a\nb\n");
    CHECK(r->exit_code == 4);
    CHECK(r->err == "err\n");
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

TEST_CASE("stream_command has no deadline, only a silence window", "[tools][process]") {
    // The child prints what the test writes into a fifo, so the test sets the pace, not sleeps
    // racing a loaded machine. The test holds the fifo open read-write: the child's open never
    // blocks, and the child sees end of file only when the test closes it.
    const lol::test::TempDir t;
    const auto fifo = [&t](const char* name) {
        const auto path = t / name;
        REQUIRE(::mkfifo(path.c_str(), 0600) == 0);
        UniqueFd fd(
            ::open(path.c_str(), O_RDWR | O_CLOEXEC)); // NOLINT(cppcoreguidelines-pro-type-vararg)
        REQUIRE(fd);
        return std::pair{path, std::move(fd)};
    };
    boost::asio::io_context io;

    // A line every window/8 for 10 lines: the run outlasts the window, no gap comes near it.
    constexpr milliseconds kWindow(2000);
    auto [talk_path, talk] = fifo("talk");
    boost::asio::co_spawn(io, talk_into(&talk, kWindow / 8), boost::asio::detached);
    std::string got;
    const auto start = std::chrono::steady_clock::now();
    auto talking = lol::test::run(io,
                                  stream_command(
                                      sh("exec cat " + talk_path.string()),
                                      [&got](std::string_view chunk) {
                                          got += chunk;
                                          return true;
                                      },
                                      kWindow));
    REQUIRE(talking);
    CHECK(talking->exit_code == 0);
    CHECK(got == "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n");
    CHECK(std::chrono::steady_clock::now() - start > kWindow); // longer than the window, not killed

    // One line, then nothing ever again: killed after the window, an error that says why.
    auto [quiet_path, quiet] = fifo("quiet");
    auto silent = lol::test::run(io,
                                 stream_command(
                                     sh("echo start; exec cat " + quiet_path.string()),
                                     [](std::string_view) { return true; },
                                     milliseconds(300)));
    REQUIRE_FALSE(silent);
    CHECK(silent.error().find("without output") != std::string::npos);
    CHECK(zombie_children().empty());
}

TEST_CASE("stream_command: output on stderr alone keeps the silence window open",
          "[tools][process]") {
    // A helper that reports progress on stderr only (git's "Receiving objects"): not silent.
    const lol::test::TempDir t;
    const auto path = t / "talk";
    REQUIRE(::mkfifo(path.c_str(), 0600) == 0);
    UniqueFd talk(
        ::open(path.c_str(), O_RDWR | O_CLOEXEC)); // NOLINT(cppcoreguidelines-pro-type-vararg)
    REQUIRE(talk);
    boost::asio::io_context io;
    constexpr milliseconds kWindow(2000);
    boost::asio::co_spawn(io, talk_into(&talk, kWindow / 8), boost::asio::detached);
    const auto start = std::chrono::steady_clock::now();
    auto r = lol::test::run(io,
                            stream_command(
                                sh("exec cat " + path.string() + " >&2"),
                                [](std::string_view) { return true; },
                                kWindow));
    REQUIRE(r);
    CHECK(r->exit_code == 0);
    CHECK(r->err == "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n");
    CHECK(std::chrono::steady_clock::now() - start > kWindow);
    CHECK(zombie_children().empty());
}

TEST_CASE("run_command feeds its input to stdin, then closes it", "[tools][process]") {
    boost::asio::io_context io;
    const auto r =
        lol::test::run(io, run_command(sh("tr a-z A-Z"), 1024, milliseconds(5000), "abc\n"));
    REQUIRE(r);
    CHECK(r->out == "ABC\n");
    // a child that never reads its stdin still ends normally; lol ignores SIGPIPE process-wide
    // (app/startup.cpp), so the write that hits the closed pipe is an error code
    const lol::test::ScopedSignal sigpipe(SIGPIPE, SIG_IGN); // back on every exit
    REQUIRE(sigpipe.ok());
    const auto ignored = lol::test::run(
        io, run_command(sh("echo done"), 1024, milliseconds(5000), std::string(1 << 20, 'x')));
    REQUIRE(ignored);
    CHECK(ignored->out == "done\n");
}
