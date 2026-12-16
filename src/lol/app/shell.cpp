#include "lol/app/shell.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <string>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

// Lazily started: its body runs wherever it is co_spawned.
boost::asio::awaitable<std::expected<CommandResult, std::string>>
run_sh(std::string command,
       std::filesystem::path cwd,
       std::chrono::milliseconds timeout,
       CommandOwner owner) {
    const std::vector<std::string> argv{"sh", "-c", std::move(command)};
    co_return run_command(argv, cwd, timeout, owner);
}

} // namespace

boost::asio::awaitable<std::expected<agent::ShellResult, std::string>>
ProcessShell::run(std::string command, std::filesystem::path cwd) {
    namespace asio = boost::asio;
    // co_spawn runs the blocking call on the pool and resumes this coroutine on its own
    // executor with the result. (co_await post(blocking_, use_awaitable) would not move it:
    // the completion is dispatched back to the awaiting coroutine's executor.)
    auto ran = co_await asio::co_spawn(blocking_,
                                       run_sh(std::move(command), std::move(cwd), timeout_, owner_),
                                       asio::use_awaitable);
    if (!ran) {
        co_return std::unexpected(ran.error());
    }
    co_return agent::ShellResult{.exit_code = ran->exit, .output = ran->out + ran->err};
}

} // namespace lol::app
