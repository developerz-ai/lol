#pragma once

#include "lol/store/clock.hpp"

#include <sys/types.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace lol::store {

// A process identity that survives PID reuse: the pid plus its start time in clock ticks since
// boot (/proc/<pid>/stat field 22). A row naming a pid is stale when that pid is gone, a zombie,
// or now belongs to a process that started at a different time.
struct ProcessId {
    pid_t pid = 0;
    std::uint64_t start = 0;

    friend bool operator==(const ProcessId&, const ProcessId&) = default;
};

[[nodiscard]] ProcessId self();

// Start time of a live (non-zombie) pid; nullopt when it does not exist or has exited.
[[nodiscard]] std::optional<std::uint64_t> start_time(pid_t pid);

[[nodiscard]] bool alive(const ProcessId& id);

// When this machine booted (`btime` of /proc/stat, however far in). A row written before it names a
// process of an earlier boot: its pid and start time say nothing about the processes running now.
// nullopt when it cannot tell: then no row can be told to be this boot's.
[[nodiscard]] std::optional<TimePoint> boot_time(const std::filesystem::path& stat = "/proc/stat");

// This machine's hostname: ledger rows from another host (a shared home) are never swept.
[[nodiscard]] std::string hostname();

} // namespace lol::store
