#pragma once

// The heavy queue seen from bash (contracts § 8): classify a command, then hold a machine-wide slot
// for as long as it runs. The ledger itself lives in store (heavy_slots); the app adapts it to
// HeavyGate. With an external `heavy` on PATH the command is prefixed instead.

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>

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
};

// The built-in pattern or one of the repo's gate commands (from its CLAUDE.md Commands block).
[[nodiscard]] bool is_heavy(std::string_view command, std::span<const std::string> gate_commands);

} // namespace lol::tools
