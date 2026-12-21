#pragma once

// Process-wide collaborators of the tools, owned by the app (composition root) and injected so
// every tool runs in tests against a fake. A null pointer means "not available on this box": the
// tool says so in its result instead of pretending.

#include "lol/guards/user_work.hpp"

#include <sys/types.h>

#include <boost/asio/any_io_executor.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools {

class TaskTable;
class PathLocks;
class HeavyGate;
class SkillSource;
class Summarizer;

namespace web {
class Http;
class SearchBackend;
} // namespace web

namespace forge {
class GhRunner;
} // namespace forge

struct BashOptions {
    std::chrono::milliseconds default_silence{120'000};
    // What silence is measured with (JobSpec::clock).
    std::function<std::chrono::steady_clock::time_point()> clock = std::chrono::steady_clock::now;
    std::chrono::milliseconds foreground_window{
        600'000};                                      // then moved to the background, not killed
    std::chrono::milliseconds fast_fail_window{1'000}; // background: checked this long for a crash
    std::chrono::milliseconds kill_grace{2'000};       // SIGTERM → this → SIGKILL
    std::chrono::milliseconds pipe_drain{2'000}; // after exit, how long a pipe holder may keep it
    bool external_heavy = false; // `heavy` on PATH: prefix commands instead of using the ledger
    std::vector<std::string> gate_commands{}; // the repo's gate commands (CLAUDE.md "Commands")
};

struct Services {
    boost::asio::any_io_executor executor{}; // where background tasks and readers run
    TaskTable& tasks;
    PathLocks& locks;
    BashOptions bash{};
    std::vector<std::string> secret_env{}; // env var names never passed to children (provider keys)
    HeavyGate* heavy = nullptr;
    SkillSource* skills = nullptr;
    Summarizer* summarizer = nullptr; // fetch's `question` pass (a cheap-model call)
    web::Http* http = nullptr;
    web::SearchBackend* search = nullptr;
    forge::GhRunner* gh = nullptr;
    // Every process group a tool starts, reported so a restart after lol was SIGKILLed can kill
    // what it left: on_spawn right after the spawn (returns a token), on_exit with that token once
    // the group is gone. Null: nothing is reported. Neither may throw.
    std::function<std::uint64_t(pid_t pgid, std::string_view cmd)> on_spawn{};
    std::function<void(std::uint64_t token)> on_exit{};
    // What was uncommitted when the current request started; bash refuses to lose it. Asked before
    // every command, from any agent's strand.
    std::function<std::shared_ptr<const guards::UserWork>()> user_work{};
    // The live one: configured keys are secrets in a commit or PR too. Empty = none configured.
    std::function<const config::Scrubber*()> scrubber{};
    boost::asio::any_io_executor blocking{}; // the blocking pool (12-architecture): walks, index
                                             // builds, scans; empty = run inline on the caller
};

} // namespace lol::tools
