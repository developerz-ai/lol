#include "lol/app/shell.hpp"

#include <boost/asio/post.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <vector>

namespace lol::app {

boost::asio::awaitable<std::expected<agent::ShellResult, std::string>>
ProcessShell::run(std::string command, std::filesystem::path cwd) {
    namespace asio = boost::asio;
    auto back = co_await asio::this_coro::executor;
    co_await asio::post(blocking_, asio::use_awaitable);
    const std::vector<std::string> argv{"sh", "-c", std::move(command)};
    auto ran = run_command(argv, cwd);
    co_await asio::post(back, asio::use_awaitable);
    if (!ran) {
        co_return std::unexpected(ran.error());
    }
    co_return agent::ShellResult{.exit_code = ran->exit, .output = ran->out + ran->err};
}

} // namespace lol::app
