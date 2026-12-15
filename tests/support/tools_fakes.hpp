#pragma once

// Shared test doubles for the tools module: file helpers over the shared TempDir, and a
// harness owning an io_context + the Services/AgentState a tool call needs, so a test is
// `h.call(read_tool(), {{"path", "a.txt"}})`.

#include "lol/tools/executor.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tasks.hpp"
#include "lol/tools/tool.hpp"

#include "support/temp_dir.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/json/value.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::test {

// Unwraps an optional the test expects to hold a value; a nullopt fails the test case. Unlike
// REQUIRE(x) then x.value(), the check is visible to bugprone-unchecked-optional-access.
template <class T>
T must(std::optional<T> value) {
    if (!value) {
        throw std::runtime_error("expected a value, got nullopt");
    }
    return std::move(*value);
}

// Writes a file under dir (creating parent dirs) and returns its path.
inline std::filesystem::path
put(const TempDir& dir, std::string_view rel, std::string_view content) {
    auto p = dir / rel;
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << content;
    return p;
}

// A file's content under dir, or "<missing: why>" so a failed expectation says what happened.
[[nodiscard]] inline std::string slurp(const TempDir& dir, std::string_view rel) {
    auto r = tools::read_file(dir / rel);
    return r ? *r : std::string("<missing: ") + r.error() + ">";
}

// Sets environment variables for one test and puts the old values back when it ends. setenv is not
// thread safe; it runs here before the test starts any thread, and only here.
class ScopedEnv {
public:
    ScopedEnv(std::initializer_list<std::pair<const char*, const char*>> vars) {
        for (const auto& [k, v] : vars) {
            const char* old = std::getenv(k); // NOLINT(concurrency-mt-unsafe)
            old_.emplace_back(k, old == nullptr ? std::nullopt : std::optional<std::string>(old));
            ::setenv(k, v, 1); // NOLINT(concurrency-mt-unsafe)
        }
    }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
    ScopedEnv(ScopedEnv&&) = delete;
    ScopedEnv& operator=(ScopedEnv&&) = delete;

    ~ScopedEnv() {
        for (const auto& [k, v] : old_) {
            if (v) {
                ::setenv(k.c_str(), v->c_str(), 1); // NOLINT(concurrency-mt-unsafe)
            } else {
                ::unsetenv(k.c_str()); // NOLINT(concurrency-mt-unsafe)
            }
        }
    }

private:
    std::vector<std::pair<std::string, std::optional<std::string>>> old_;
};

// Runs one awaitable to completion on io (and anything it spawned that finishes with it).
template <typename T>
T run(boost::asio::io_context& io, boost::asio::awaitable<T> aw) {
    auto fut = boost::asio::co_spawn(io, std::move(aw), boost::asio::use_future);
    io.restart();
    while (fut.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (io.run_one() == 0) {
            io.restart();
        }
    }
    return fut.get();
}

// Runs the io_context until pred() holds or the deadline passes; returns pred().
template <typename Pred>
bool run_until(boost::asio::io_context& io,
               Pred pred,
               std::chrono::milliseconds deadline = std::chrono::milliseconds(10'000)) {
    const auto end = std::chrono::steady_clock::now() + deadline;
    io.restart();
    while (!pred() && std::chrono::steady_clock::now() < end) {
        io.run_for(std::chrono::milliseconds(20));
        io.restart();
    }
    return pred();
}

struct ToolHarness {
    boost::asio::io_context io;
    TempDir dir;
    tools::PathLocks locks;
    tools::TaskTable tasks;
    tools::Services services{.executor = io.get_executor(), .tasks = tasks, .locks = locks};
    tools::AgentState agent;
    std::filesystem::path cwd = dir.path();
    std::filesystem::path repo_root;
    int calls = 0;

    ToolHarness() {
        services.bash.kill_grace = std::chrono::milliseconds(300);
        services.bash.pipe_drain = std::chrono::milliseconds(300);
    }

    tools::Ctx ctx() {
        return tools::Ctx{.cwd = cwd,
                          .repo_root = repo_root,
                          .scratch_dir = dir.path() / "tmp" / "lol",
                          .session_id = "test-session",
                          .call_id = "call_" + std::to_string(++calls),
                          .services = services,
                          .agent = agent};
    }

    // Calls a tool directly (no repair, no output bound); cwd changes are kept.
    tools::ToolResult call(const tools::Tool& tool, boost::json::object args) {
        auto c = ctx();
        auto r = run(io, tool.run(args, c));
        cwd = c.cwd;
        return r;
    }

    // Through the executor seam (repair, validation, bounds, reminders).
    tools::ToolResult
    call(tools::Executor& exec, std::string_view name, const boost::json::value& args) {
        auto c = ctx();
        auto r = run(io, exec.call(name, args, c));
        cwd = c.cwd;
        return r;
    }
};

} // namespace lol::test
