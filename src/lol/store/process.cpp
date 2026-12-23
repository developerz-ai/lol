#include "lol/store/process.hpp"

#include "lol/os/process.hpp"

#include <unistd.h>

#include <array>
#include <chrono>
#include <string>

namespace lol::store {

ProcessId self() {
    const pid_t pid = getpid();
    return ProcessId{.pid = pid, .start = start_time(pid).value_or(0)};
}

std::optional<std::uint64_t> start_time(pid_t pid) {
    return pid <= 0 ? std::nullopt : os::start_time(pid);
}

bool alive(const ProcessId& id) {
    const auto start = start_time(id.pid);
    return start && (id.start == 0 || *start == id.start);
}

std::optional<TimePoint> boot_time(const std::filesystem::path& stat) {
    return os::boot_time(stat).transform(
        [](std::int64_t seconds) { return TimePoint{std::chrono::seconds{seconds}}; });
}

std::string hostname() {
    std::array<char, 256> name{};
    if (gethostname(name.data(), name.size() - 1) != 0) {
        return "localhost";
    }
    return {name.data()};
}

} // namespace lol::store
