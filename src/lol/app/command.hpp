#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <span>
#include <string>

namespace lol::app {

struct CommandResult {
    int exit = -1; // exit status; -1 when killed by a signal
    std::string out;
    std::string err;
};

// Runs argv[0] (PATH lookup) in `cwd` with stdin from /dev/null, the child in its own process
// group, and waits for it; stdout and stderr are captured. Errors are spawn failures only: a
// non-zero exit is a result, for the caller to judge.
using RunCommand = std::function<std::expected<CommandResult, std::string>(
    std::span<const std::string> argv, const std::filesystem::path& cwd)>;

[[nodiscard]] std::expected<CommandResult, std::string>
run_command(std::span<const std::string> argv, const std::filesystem::path& cwd);

} // namespace lol::app
