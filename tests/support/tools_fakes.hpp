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

#include "support/process_state.hpp"
#include "support/temp_dir.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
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

// Waits for what another thread does, with no io_context to run: whether pred() held at one look,
// the last of them after `cap` (the way out of a red run, never the expected wait).
template <typename Pred>
bool poll_until(Pred pred, std::chrono::milliseconds cap = std::chrono::seconds(30)) {
    const auto end = std::chrono::steady_clock::now() + cap;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= end) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Runs the io_context until pred() holds or the deadline passes: whether it held.
template <typename Pred>
bool run_until(boost::asio::io_context& io,
               Pred pred,
               std::chrono::milliseconds deadline = std::chrono::milliseconds(10'000)) {
    const auto end = std::chrono::steady_clock::now() + deadline;
    io.restart();
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= end) {
            return false;
        }
        io.run_one_for(std::chrono::milliseconds(20)); // one handler, then pred() again
        io.restart();
    }
    return true;
}

// A fifo in `dir` the test writes and a command reads (`read -r _ < '<path>'`, `cat '<path>'`): the
// test decides when the command goes on, not a sleep racing a loaded machine. The test holds it
// open both ways, so the command's open never blocks and nothing said is lost before it reads; it
// sees end of file once the test closed it (close only what the command has opened).
class TalkPipe {
public:
    explicit TalkPipe(const TempDir& dir, std::string_view name = "talk") : path_(dir / name) {
        if (::mkfifo(path_.c_str(), 0600) != 0) {
            throw std::runtime_error("mkfifo failed: " + path_.string());
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        fd_ = tools::UniqueFd(::open(path_.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC));
    }

    [[nodiscard]] std::string path() const { return path_.string(); }

    // False when it was not taken whole (closed, or over the pipe's 64 KiB with no reader).
    [[nodiscard]] bool say(std::string_view text) {
        return ::write(fd_.get(), text.data(), text.size()) == static_cast<ssize_t>(text.size());
    }

    void close() { fd_ = tools::UniqueFd(); }

private:
    std::filesystem::path path_;
    tools::UniqueFd fd_;
};

struct ToolHarness {
    boost::asio::io_context io;
    TempDir dir;
    TempDir pad; // the session's scratchpad: outside the repo, as lol's is
    tools::PathLocks locks;
    tools::TaskTable tasks;
    tools::Services services{.executor = io.get_executor(), .tasks = tasks, .locks = locks};
    tools::AgentState agent;
    std::filesystem::path cwd = dir.path();
    std::filesystem::path repo_root;
    tools::UserLines user; // who types while a call runs
    int calls = 0;

    ToolHarness() {
        services.bash.kill_grace = std::chrono::milliseconds(300);
        services.bash.pipe_drain = std::chrono::milliseconds(300);
        services.bash.min_silence = std::chrono::milliseconds(1); // a test asks for short windows
    }

    tools::Ctx ctx() {
        return tools::Ctx{.cwd = cwd,
                          .repo_root = repo_root,
                          .scratch_dir = dir.path() / "tmp" / "lol",
                          .scratchpad = pad.path(),
                          .session_id = "test-session",
                          .call_id = "call_" + std::to_string(++calls),
                          .services = services,
                          .agent = agent,
                          .user = user};
    }

    // Calls a tool directly (no repair, no output bound); cwd changes are kept.
    tools::ToolResult call(const tools::Tool& tool, boost::json::object args) {
        auto c = ctx();
        auto r = run(io, tool.run(args, c));
        cwd = c.cwd;
        return r;
    }

    // A call left running: the test runs `io` until it is done, and may act meanwhile.
    struct Running {
        tools::Ctx ctx;
        boost::json::object args;
        std::future<tools::ToolResult> result;

        [[nodiscard]] bool done() const {
            return result.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }
    };

    std::unique_ptr<Running> start(const tools::Tool& tool, boost::json::object args) {
        auto r =
            std::make_unique<Running>(Running{.ctx = ctx(), .args = std::move(args), .result = {}});
        r->result = boost::asio::co_spawn(io, tool.run(r->args, r->ctx), boost::asio::use_future);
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
