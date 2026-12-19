#pragma once

// The heavy queue seen from bash (contracts § 8): classify a command, then hold a machine-wide slot
// for as long as it runs. The ledger itself lives in store (heavy_slots); the app adapts it to
// HeavyGate. With an external `heavy` on PATH the command is prefixed instead.

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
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

class HeavyGate {
public:
    HeavyGate() = default;
    HeavyGate(const HeavyGate&) = delete;
    HeavyGate& operator=(const HeavyGate&) = delete;
    HeavyGate(HeavyGate&&) = delete;
    HeavyGate& operator=(HeavyGate&&) = delete;
    virtual ~HeavyGate() = default;

    // Parks (no polling by the model) until a slot is free.
    [[nodiscard]] virtual boost::asio::awaitable<
        std::expected<std::unique_ptr<HeavyLease>, std::string>>
    acquire(std::string label) = 0;

    // The same in the larger pool of light commands (Weight::small). A gate without one queues
    // them with the heavy ones.
    [[nodiscard]] virtual boost::asio::awaitable<
        std::expected<std::unique_ptr<HeavyLease>, std::string>>
    acquire_small(std::string label) {
        return acquire(std::move(label));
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

} // namespace lol::tools
