#include "lol/app/record_gate.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace asio = boost::asio;
using namespace std::chrono_literals;
using lol::app::RecordGate;

namespace {

// Says whether a call reached it before the record was complete.
class Tools final : public lol::agent::Toolbox {
public:
    std::atomic<bool> complete{false};
    std::atomic<int> early{0};
    std::atomic<int> calls{0};

    [[nodiscard]] std::vector<lol::provider::ToolDef> defs() const override { return {}; }

    [[nodiscard]] bool parallel_safe(const lol::provider::ToolCall& /*call*/) const override {
        return true;
    }

    asio::awaitable<lol::agent::CallOutcome> call(const lol::provider::ToolCall& /*call*/,
                                                  const lol::agent::CallContext& /*ctx*/) override {
        ++calls;
        early += complete ? 0 : 1;
        co_return lol::agent::CallOutcome{};
    }

    std::vector<std::string> steps;
    std::vector<std::filesystem::path> forgotten;

    asio::awaitable<void> begin_step(std::string_view agent) override {
        steps.emplace_back(agent);
        co_return;
    }

    void forget_reads(std::string_view /*agent*/,
                      std::span<const std::filesystem::path> paths) override {
        forgotten.assign(paths.begin(), paths.end());
    }

    std::vector<std::string> gone;

    void forget_shown(std::string_view /*agent*/, std::span<const std::string> ids) override {
        gone.assign(ids.begin(), ids.end());
    }

    asio::awaitable<std::string>
    files_now(std::string_view /*agent*/, std::filesystem::path start, std::string since) override {
        co_return since + " files of " + start.string();
    }
};

asio::awaitable<void> pause(std::chrono::milliseconds time) {
    asio::steady_timer timer{co_await asio::this_coro::executor, time};
    co_await timer.async_wait(asio::use_awaitable);
}

asio::awaitable<void> call(RecordGate* gate, std::string name) {
    const lol::provider::ToolCall call{.id = "c", .name = std::move(name), .args = {}};
    (void)co_await gate->call(call, {.agent = "main", .cwd = {}});
}

// Records, the first time by throwing (as an Esc does).
asio::awaitable<void> throws_once(int* tries, Tools* tools) {
    if (++*tries == 1) {
        throw std::runtime_error{"no record"};
    }
    tools->complete = true;
    co_return;
}

asio::awaitable<void> slow_record(std::atomic<int>* records, Tools* tools) {
    ++*records;
    co_await pause(50ms);
    tools->complete = true;
}

// The first record waits a minute and is ended by `esc`, posted so that it lands once the wait
// began: no test depends on how fast anything is.
asio::awaitable<void> first_hangs(int* tries, Tools* tools, asio::cancellation_signal* esc) {
    if (++*tries == 1) {
        asio::post(co_await asio::this_coro::executor,
                   [esc] { esc->emit(asio::cancellation_type::terminal); });
        co_await pause(60s);
    }
    tools->complete = true;
}

asio::awaitable<void> count_record(int* records) {
    ++*records;
    co_return;
}

} // namespace

TEST_CASE("record gate: a record that throws lets nothing through and the next call retries",
          "[app]") {
    asio::io_context io;
    Tools tools;
    int tries = 0;
    RecordGate gate(tools, io.get_executor(), [&] { return throws_once(&tries, &tools); });
    auto first = asio::co_spawn(io, call(&gate, "bash"), asio::use_future);
    io.run();
    CHECK_THROWS_AS(first.get(), std::runtime_error);
    CHECK(tools.calls == 0);
    CHECK_FALSE(gate.recorded());

    io.restart();
    asio::co_spawn(io, call(&gate, "bash"), asio::detached);
    io.run();
    CHECK(tries == 2);
    CHECK(tools.calls == 1);
    CHECK(tools.early == 0);
    CHECK(gate.recorded());
}

TEST_CASE("record gate: calls side by side wait for one record", "[app][concurrency]") {
    asio::thread_pool pool{4};
    Tools tools;
    std::atomic<int> records{0};
    RecordGate gate(tools, pool.get_executor(), [&] { return slow_record(&records, &tools); });
    for (int i = 0; i < 32; ++i) {
        asio::co_spawn(asio::make_strand(pool), call(&gate, "bash"), asio::detached);
    }
    pool.join();
    CHECK(records == 1);
    CHECK(tools.calls == 32);
    CHECK(tools.early == 0);
}

TEST_CASE("record gate: an Esc while one records hands the record to the next", "[app]") {
    asio::io_context io;
    const auto strand = asio::make_strand(io);
    Tools tools;
    int tries = 0;
    asio::cancellation_signal esc;
    RecordGate gate(tools, io.get_executor(), [&] { return first_hangs(&tries, &tools, &esc); });
    std::exception_ptr stopped;
    asio::co_spawn(strand,
                   call(&gate, "bash"),
                   asio::bind_cancellation_slot(esc.slot(),
                                                [&](const std::exception_ptr& e) { stopped = e; }));
    asio::co_spawn(strand, call(&gate, "bash"), asio::detached); // waits for the first
    io.run();
    CHECK(stopped != nullptr);
    CHECK(tries == 2);
    CHECK(tools.calls == 1);
    CHECK(tools.early == 0);
}

TEST_CASE("record gate: what only looks waits for nothing", "[app]") {
    asio::io_context io;
    Tools tools;
    int records = 0;
    RecordGate gate(tools, io.get_executor(), [&] { return count_record(&records); });
    for (const auto* name : {"read", "grep", "glob", "web", "todo", "done_when"}) {
        asio::co_spawn(io, call(&gate, name), asio::detached);
    }
    io.run();
    CHECK(tools.calls == 6);
    CHECK(records == 0);
    for (const auto* name : {"bash", "edit", "write", "skill", "task", "send", "mcp_call", "new"}) {
        INFO(name);
        CHECK_FALSE(lol::app::only_looks(name));
    }
}

TEST_CASE("record gate: what left the history, and what the files hold, pass it by", "[app]") {
    Tools tools;
    asio::io_context io;
    int records = 0;
    RecordGate gate(tools, io.get_executor(), [&] { return count_record(&records); });
    const std::vector<std::string> gone{"r1", "b1#2"};
    gate.forget_shown("main", gone);
    CHECK(tools.gone == gone);
    const std::filesystem::path root{"/repo"};
    auto files = asio::co_spawn(io, gate.files_now("main", root, "the"), asio::use_future);
    io.run();
    CHECK(files.get() == "the files of /repo");
    CHECK(records == 0); // nobody works yet: nothing to record
}

TEST_CASE("record gate: each step and each spilled read reach the tools behind it", "[app]") {
    // Before: the gate kept main's steps to itself, so main heard of no file changed on disk.
    Tools tools;
    asio::io_context io;
    RecordGate gate(tools, io.get_executor(), [] { return pause(0ms); });
    auto stepped = asio::co_spawn(io, gate.begin_step("main"), asio::use_future);
    io.run();
    stepped.get();
    CHECK(tools.steps == std::vector<std::string>{"main"});
    const std::vector<std::filesystem::path> spilled{"a.cpp"};
    gate.forget_reads("main", spilled);
    CHECK(tools.forgotten == spilled);
}
