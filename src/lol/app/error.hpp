#pragma once

#include <csignal>
#include <string>
#include <string_view>
#include <utility>

namespace lol::app {

// What `lol` exits with (01-cli.md § Exit codes). The REPL uses only ok, config and stopped.
enum class Exit : int {
    done = 0,    // done and verified
    stopped = 1, // stopped with a reason
    config = 2,  // config / provider / usage error
    budget = 3,  // --max-cost or --max-turns reached
    input = 4,   // needs input: main asked with nobody at the keyboard (decision 017)
};

// The status a shell gives a process that a closed pipe killed: what `lol models | head -1` exits
// with once its reader is gone.
inline constexpr int kClosedPipe = 128 + SIGPIPE;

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

// lol cannot start, or go on, as it is set up.
[[nodiscard]] inline Error setup_error(std::string message, std::string fix = {}) {
    return Error{.exit = Exit::config, .message = std::move(message), .fix = std::move(fix)};
}

// The fix under `no provider configured`: either way in one line, the environment's first.
inline constexpr std::string_view kNoProviderFix =
    "export OPENROUTER_API_KEY=… (or ANTHROPIC_API_KEY, OPENAI_API_KEY, ZAI_API_KEY), or run: lol "
    "init";

} // namespace lol::app
