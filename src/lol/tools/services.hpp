#pragma once

// Process-wide collaborators of the tools, owned by the app (composition root) and injected so
// every tool runs in tests against a fake. A null pointer means "not available on this box": the
// tool says so in its result instead of pretending.

#include <boost/asio/any_io_executor.hpp>

#include <chrono>
#include <string>
#include <vector>

namespace lol::tools {

class TaskTable;
class PathLocks;
class HeavyGate;
class SkillSource;
class Snapshots;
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
    Snapshots* snapshots = nullptr;
    Summarizer* summarizer = nullptr; // fetch's `question` pass (a cheap-model call)
    web::Http* http = nullptr;
    web::SearchBackend* search = nullptr;
    forge::GhRunner* gh = nullptr;
};

} // namespace lol::tools
