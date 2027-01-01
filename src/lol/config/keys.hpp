#pragma once

#include "lol/config/env.hpp"
#include "lol/config/error.hpp"
#include "lol/proc/spawn.hpp"

#include <chrono>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {

// Runs a `!command` key and returns its stdout. Injected so tests never spawn a shell.
using CommandRunner = std::function<std::expected<std::string, Error>(std::string_view command)>;

inline constexpr std::chrono::milliseconds kKeyCommandTimeout{30'000};
// Before a command that did not end in its time is run again: whoever asks meanwhile, in the same
// start, gets its error and waits no second time.
inline constexpr std::chrono::milliseconds kKeyCommandRest{60'000};

// `/bin/sh -c <command>` in its own process group: stdin and stderr are /dev/null (stderr would
// corrupt the REPL), stdout is captured (capped at 64 KiB). One deadline covers reading and exit;
// on any failure the whole group is killed, so no helper outlives it. An error names neither the
// command (it may carry a credential) nor its output.
// `watch` is told of its group, so that a command still waiting for input ends with lol; `stop`
// ends it at once.
[[nodiscard]] CommandRunner shell_runner(proc::GroupWatch watch = {},
                                         std::chrono::milliseconds timeout = kKeyCommandTimeout,
                                         std::stop_token stop = {});

// Turns key specs into key values: a literal as is, `$VAR` from the environment, `!command` by
// running it once (the app holds one resolver per process). A successful command output is cached
// in memory, never written anywhere; a failed one is not cached, so the next resolve retries it
// (one that took too long only after `rest`).
// Thread-safe: a slow command blocks only who has no value of that same command yet.
class KeyResolver {
public:
    KeyResolver(EnvLookup env, CommandRunner run, std::chrono::milliseconds rest = kKeyCommandRest);

    [[nodiscard]] std::expected<std::string, Error> resolve(std::string_view spec);

    // Whether renew(spec, refused), or resolve(spec), would run a command now, which may take its
    // whole time.
    [[nodiscard]] bool runs_command(std::string_view spec, std::string_view refused = {}) const;

    // The provider refused `refused`, a value resolve(spec) gave: what a `!command` printed may
    // have run out, so it runs once more. Of several that ask, one runs it and all get what it
    // printed, which is `refused` when it has no other. An error for a literal or a `$VAR`: lol
    // cannot get another one.
    [[nodiscard]] std::expected<std::string, Error> renew(std::string_view spec,
                                                          std::string_view refused);

    // Every value resolved so far: the scrubber's input (scrub.hpp).
    [[nodiscard]] std::vector<std::string> resolved_values() const;

private:
    struct Command {
        std::mutex running; // held for a run; mutex_ guards the rest
        std::optional<std::string> value;
        int runs = 0;              // that ended
        std::optional<Error> late; // of the last one, when it took too long
        std::chrono::steady_clock::time_point late_at;
    };

    // With mutex_ held: why it is not to be run again yet.
    [[nodiscard]] std::optional<Error> rests(const Command& command) const;

    [[nodiscard]] std::expected<std::string, Error> run_once(const std::string& command,
                                                             std::string_view refused = {});
    void remember(const std::string& value);

    EnvLookup env_;
    CommandRunner run_;
    std::chrono::milliseconds rest_;
    mutable std::mutex mutex_; // guards commands_ and resolved_
    std::map<std::string, std::shared_ptr<Command>, std::less<>> commands_;
    std::vector<std::string> resolved_;
};

} // namespace lol::config
