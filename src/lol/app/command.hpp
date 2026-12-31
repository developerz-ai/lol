#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::app {

// What run_command keeps of a child's output: stdout from its start, stderr from its end (the
// diagnostics are last). The rest is read and dropped, so a verbose child cannot grow lol.
inline constexpr std::size_t kOutputCap = 4UZ * 1024 * 1024;
inline constexpr std::size_t kErrorTail = 64UZ * 1024;

class ProcessGuard;
class SecretEnv;

// Who a command belongs to. `guard`, when there is one, kills its process group should lol die
// before it: the program starts only once the guard knows that group. A stop request ends it. With
// a `grace` that is how long the group has to end by itself, and what it printed until then is the
// result; without one the run is an error, as past its timeout. `secrets`: the env vars the command
// does not get, as of its start: a project's setup script, a git hook or a command file's `!cmd` is
// not lol's code. `out_cap`: how much of its stdout is kept, for a caller that needs all of a long
// list. `env`: its whole environment (KEY=VALUE), in place of lol's less `secrets`. `scrubber`: the
// keys known now, null for the key shapes alone; they are out of its stderr, and no cut goes
// through one.
struct CommandOwner {
    std::stop_token stop{};
    ProcessGuard* guard = nullptr;
    std::chrono::milliseconds grace{};
    const SecretEnv* secrets = nullptr;
    std::size_t out_cap = kOutputCap;
    std::optional<std::vector<std::string>> env{};
    std::function<const config::Scrubber*()> scrubber{};
};

struct CommandResult {
    int exit = -1; // exit status; -1 when killed by a signal
    std::string out;
    std::string err;        // for whoever reads why: no key in it
    bool truncated = false; // a stream went past its cap
    bool stopped = false;   // a stop request ended it, within the owner's grace
};

// Runs argv[0] (PATH lookup) in `cwd` with stdin from /dev/null, the child in its own process
// group, and waits for it, then kills what it left in that group (a background helper never
// outlives the call, nor delays it by holding the output open); stdout and stderr are captured
// within kOutputCap / kErrorTail. Errors are spawn failures and timeouts only: a non-zero exit is a
// result, for the caller to judge. `timeout` bounds the whole run, output and exit: past it the
// group is asked to end (TERM), killed half a second later and reaped, and the run is an error. A
// stop request ends it the same way, within kStopPoll, when the owner gives no grace.
using RunCommand = std::function<std::expected<CommandResult, std::string>(
    std::span<const std::string> argv, const std::filesystem::path& cwd)>;

inline constexpr std::chrono::milliseconds kCommandTimeout{std::chrono::minutes{2}};
inline constexpr std::chrono::milliseconds kStopPoll{20};

[[nodiscard]] std::expected<CommandResult, std::string>
run_command(std::span<const std::string> argv,
            const std::filesystem::path& cwd,
            std::chrono::milliseconds timeout = kCommandTimeout,
            const CommandOwner& owner = {});

} // namespace lol::app
