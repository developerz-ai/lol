// Read-only calls of one step run side by side (plan 2026/12/18/101, parallel tool calls): real
// `read` calls through the executor, their disk work on a real blocking pool, the agent's state
// touched only on its strand. TSan runs this ([concurrency]).
#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"

#include "support/tools_fakes.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace json = boost::json;
using namespace lol::tools;

// One read of f<file>.txt, its first lines.
asio::awaitable<std::string> read_one(LocalExecutor* exec, lol::test::ToolHarness* h, int file) {
    auto ctx = h->ctx(); // on the strand: the harness counter is not shared
    ctx.context_window = 1'000'000;
    auto r = co_await exec->call(
        "read", json::object{{"path", std::format("f{}.txt", file)}, {"limit", 5}}, ctx);
    co_return std::move(r.content);
}

// Six reads (files first … first+5) on `strand`, all at once or one after the other; the results
// in call order.
asio::awaitable<std::vector<std::string>>
read_all(LocalExecutor* exec,
         lol::test::ToolHarness* h,
         asio::strand<asio::io_context::executor_type> strand,
         int first,
         bool together) {
    std::vector<std::string> out;
    if (!together) {
        for (int i = 0; i < 6; ++i) {
            out.push_back(co_await read_one(exec, h, first + i));
        }
        co_return out;
    }
    using Op = decltype(asio::co_spawn(strand, read_one(exec, h, 0), asio::deferred));
    std::vector<Op> ops;
    for (int i = 0; i < 6; ++i) {
        ops.push_back(asio::co_spawn(strand, read_one(exec, h, first + i), asio::deferred));
    }
    auto awaited = co_await asio::experimental::make_parallel_group(std::move(ops))
                       .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
    auto& [order, errors, results] = awaited;
    (void)order;
    for (std::size_t i = 0; i < results.size(); ++i) {
        out.push_back(errors[i] ? std::string("threw") : std::move(results[i]));
    }
    co_return out;
}

std::vector<std::string> read_six(lol::test::ToolHarness& h,
                                  const Registry& registry,
                                  asio::io_context& io,
                                  int first,
                                  bool together) {
    LocalExecutor exec(registry);
    auto strand = asio::make_strand(io);
    return asio::co_spawn(strand, read_all(&exec, &h, strand, first, together), asio::use_future)
        .get();
}

} // namespace

TEST_CASE("executor: reads of one step run side by side on the pool, results in call order",
          "[tools][executor][concurrency][slow]") {
    lol::test::ToolHarness h;
    // Twelve files: each timing reads six of its own, so neither finds the other's line index
    // cached; both read from the page cache, which writing them just filled.
    for (int i = 0; i < 6; ++i) {
        const auto name = std::format("file {} line ", i);
        std::string text;
        for (int line = 0; line < 80'000; ++line) {
            text += name + std::to_string(line) + '\n';
        }
        REQUIRE(text.size() > kMapAboveBytes); // read through a mapping, on the pool
        lol::test::put(h.dir, std::format("f{}.txt", i), text);
        lol::test::put(h.dir, std::format("f{}.txt", i + 6), text);
    }
    Registry registry;
    REQUIRE(register_builtins(registry, BuiltinOptions{}));
    asio::thread_pool blocking(4);
    h.services.blocking = blocking.get_executor();
    asio::io_context io;
    auto guard = asio::make_work_guard(io);
    std::vector<std::jthread> threads;
    for (int t = 0; t < 2; ++t) {
        threads.emplace_back([&io] { io.run(); });
    }
    const auto timed = [&](int first, bool together) {
        const auto start = std::chrono::steady_clock::now();
        auto out = read_six(h, registry, io, first, together);
        return std::pair{out,
                         std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)};
    };
    const auto [serial, serial_ms] = timed(0, false);
    const auto [parallel, parallel_ms] = timed(6, true);
    guard.reset();
    io.stop();
    threads.clear();
    blocking.join();
    REQUIRE(parallel.size() == 6);
    for (int i = 0; i < 6; ++i) {
        INFO(parallel[static_cast<std::size_t>(i)]);
        CHECK(parallel[static_cast<std::size_t>(i)].contains(std::format("file {} line 0", i)));
        CHECK(serial[static_cast<std::size_t>(i)].contains(std::format("file {} line 0", i)));
    }
    for (int i = 0; i < 12; ++i) {
        CHECK(h.agent.files.seen(h.dir / std::format("f{}.txt", i)));
    }
    WARN(std::format(
        "6 reads: serial {} ms, parallel {} ms", serial_ms.count(), parallel_ms.count()));
}
