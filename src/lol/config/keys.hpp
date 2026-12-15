#pragma once

#include "lol/config/env.hpp"
#include "lol/config/error.hpp"

#include <expected>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {

// Runs a `!command` key and returns its stdout. Injected so tests never spawn a shell.
using CommandRunner = std::function<std::expected<std::string, Error>(std::string_view command)>;

// `/bin/sh -c <command>`: stdin and stderr are /dev/null (stderr would corrupt the REPL), stdout is
// captured (capped at 64 KiB). Non-zero exit or a signal is an error that never shows the output.
[[nodiscard]] CommandRunner shell_runner();

// Turns key specs into key values: a literal as is, `$VAR` from the environment, `!command` by
// running it once per process (cached in memory, never written anywhere). Thread-safe.
class KeyResolver {
public:
    KeyResolver(EnvLookup env, CommandRunner run);

    [[nodiscard]] std::expected<std::string, Error> resolve(std::string_view spec);

    // Every value resolved so far: the scrubber's input (scrub.hpp).
    [[nodiscard]] std::vector<std::string> resolved_values() const;

private:
    EnvLookup env_;
    CommandRunner run_;
    mutable std::mutex mutex_;
    std::map<std::string, std::string, std::less<>> commands_; // command → output
    std::vector<std::string> resolved_;
};

} // namespace lol::config
