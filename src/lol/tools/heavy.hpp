#pragma once

// The heavy queue seen from bash (contracts § 8): classify a command, then hold a machine-wide slot
// for as long as it runs or, in the background, builds (Job::share_slot). The ledger itself lives
// in store (heavy_slots); the app adapts it to HeavyGate. With an external `heavy` on PATH the
// command is prefixed instead.

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace lol::tools {

// Released in its destructor: on exit, on cancel, on kill. A dead holder is freed by the ledger's
// pid check.
class HeavyLease {
public:
    HeavyLease() = default;
    HeavyLease(const HeavyLease&) = delete;
    HeavyLease& operator=(const HeavyLease&) = delete;
    HeavyLease(HeavyLease&&) = delete;
    HeavyLease& operator=(HeavyLease&&) = delete;
    virtual ~HeavyLease() = default;
};

// Why a queued command has not started: every slot of its pool is taken.
struct HeavyWait {
    std::string
        holder{};       // the command in the slot that is held longest, one line; empty: not known
    std::string repo{}; // where that runs; empty: not known
    int ahead = 0;      // commands that wait in front of this one
    bool gave_up = false; // it waits no more, and has not begun: it was stopped in the line
};

using OnHeavyWait = std::function<void(const HeavyWait&)>;

class HeavyGate {
public:
    HeavyGate() = default;
    HeavyGate(const HeavyGate&) = delete;
    HeavyGate& operator=(const HeavyGate&) = delete;
    HeavyGate(HeavyGate&&) = delete;
    HeavyGate& operator=(HeavyGate&&) = delete;
    virtual ~HeavyGate() = default;

    // Parks (no polling by the model) until a slot is free. `label`: the command, as others that
    // wait for its slot are told of it. `waits` is called once, when none was free at the first
    // try; it may be empty.
    [[nodiscard]] virtual boost::asio::awaitable<
        std::expected<std::unique_ptr<HeavyLease>, std::string>>
    acquire(std::string label, OnHeavyWait waits) = 0;

    // The same in the larger pool of light commands (Weight::small). A gate without one queues
    // them with the heavy ones.
    [[nodiscard]] virtual boost::asio::awaitable<
        std::expected<std::unique_ptr<HeavyLease>, std::string>>
    acquire_small(std::string label, OnHeavyWait waits) {
        return acquire(std::move(label), std::move(waits));
    }
};

enum class Weight : std::uint8_t {
    light, // runs at once
    small, // one test file or one filtered test: the small pool
    heavy, // a gate, a build, a whole test suite: the heavy pool
};

// Each simple command of the line is judged by what it runs: its command word (after env
// assignments and wrappers such as time, nice, timeout, heavy, npx, `python -m`) and that
// program's subcommand, never by words in its arguments, so `grep -r test` is light. A test runner
// pointed at one file or one filter is small; a build, a check or a whole suite is heavy; so is a
// line holding one of the repo's gate commands (its CLAUDE.md Commands block). The heaviest
// simple command decides.
[[nodiscard]] Weight weigh(std::string_view command, std::span<const std::string> gate_commands);

[[nodiscard]] inline bool is_heavy(std::string_view command,
                                   std::span<const std::string> gate_commands) {
    return weigh(command, gate_commands) != Weight::light;
}

// A program, named without its directory, that only looks, moves files or talks to somebody, or a
// word of the shell's own: how it ended says nothing of the code. Any other may be a check that
// weigh() does not know.
[[nodiscard]] bool proves_nothing(std::string_view program);

// Whether a command, its words from the program on, is known to leave the files of a checkout as
// they are: `ls`, `git commit`, `sed -n 3p`. Where its output goes is not looked at.
[[nodiscard]] bool changes_no_file(std::span<const std::string> command);

} // namespace lol::tools
