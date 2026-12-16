#pragma once

#include <string>

namespace lol::app {

// What `lol` exits with (01-cli.md § Exit codes). The REPL uses only ok, config and stopped.
enum class Exit : int {
    done = 0,    // done and verified
    stopped = 1, // stopped with a reason
    config = 2,  // config / provider / usage error
    budget = 3,  // --max-cost or --max-turns reached
};

[[nodiscard]] constexpr int code(Exit e) noexcept {
    return static_cast<int>(e);
}

// A user-facing failure (contracts § 13): printed as `lol: <message>` and, when known,
// `fix: <fix>`. Never holds a key value.
struct Error {
    Exit exit = Exit::stopped;
    std::string message;
    std::string fix;
};

} // namespace lol::app
