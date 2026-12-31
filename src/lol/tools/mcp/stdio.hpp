#pragma once

// MCP over stdio: newline-delimited JSON-RPC on the server's stdin/stdout. The server runs in its
// own process group with a closed env floor plus its declared env (never lol's provider keys);
// stderr is drained into a bounded tail for error reports.

#include "lol/tools/mcp/config.hpp"
#include "lol/tools/mcp/transport.hpp"
#include "lol/tools/process.hpp"

#include <boost/asio/any_io_executor.hpp>

#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace lol::tools::mcp {

// PATH HOME USER LANG LC_ALL TZ TMPDIR XDG_* + proxy/CA variables from `env`, then the declared
// env.
[[nodiscard]] std::vector<std::string> server_environment(const ServerConfig& c,
                                                          const EnvLookup& env);

struct StdioOptions {
    std::chrono::milliseconds exit_wait{2000}; // after stdin closes, before the kill ladder
    std::chrono::milliseconds kill_grace{2000};
    // After its end, for what it said last: a process of another session may hold its pipes.
    std::chrono::milliseconds drain_wait{500};
    SpawnHooks hooks{}; // the server's process group, reported like any tool's (Services)
    std::function<const config::Scrubber*()> scrubber{}; // Services::scrubber, for what it prints
};

[[nodiscard]] std::expected<std::shared_ptr<Transport>, std::string>
start_stdio(const boost::asio::any_io_executor& executor,
            const ServerConfig& config,
            const std::filesystem::path& cwd,
            StdioOptions options = {});

} // namespace lol::tools::mcp
