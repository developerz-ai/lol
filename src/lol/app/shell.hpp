#pragma once

#include "lol/agent/ports.hpp"
#include "lol/app/command.hpp"

#include <boost/asio/any_io_executor.hpp>

#include <chrono>

namespace lol::app {

// agent::Shell for the harness's own short commands (git status, gh pr list, a command file's
// `!cmd`): `sh -c` through run_command (own process group, stdin from /dev/null, killed on
// timeout or at a stop request), on a blocking pool so the agent strand never waits on a child.
class ProcessShell final : public agent::Shell {
public:
    explicit ProcessShell(boost::asio::any_io_executor blocking,
                          std::chrono::milliseconds timeout = kCommandTimeout,
                          CommandOwner owner = {})
        : blocking_(std::move(blocking)), timeout_(timeout), owner_(std::move(owner)) {}

    boost::asio::awaitable<std::expected<agent::ShellResult, std::string>>
    run(std::string command, std::filesystem::path cwd) override;

private:
    boost::asio::any_io_executor blocking_;
    std::chrono::milliseconds timeout_;
    CommandOwner owner_;
};

} // namespace lol::app
