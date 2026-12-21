#include "lol/store/process.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <charconv>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

namespace lol::store {

namespace {

// One read: the kernel builds /proc/<pid>/stat whole on read, and it is well under 1 KiB.
std::optional<std::string> read_stat(pid_t pid) {
    const std::string path = "/proc/" + std::to_string(pid) + "/stat";
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return std::nullopt;
    }
    std::array<char, 4096> buf{};
    const ssize_t n = ::read(fd, buf.data(), buf.size());
    ::close(fd);
    if (n <= 0) {
        return std::nullopt;
    }
    return std::string(buf.data(), static_cast<std::size_t>(n));
}

// Field n (1-based, n >= 3) of a /proc/<pid>/stat line. Field 2 (comm) may hold spaces and ')',
// so counting starts after the last ')'.
std::optional<std::string_view> stat_field(std::string_view stat, int field) {
    const auto close = stat.rfind(')');
    if (close == std::string_view::npos) {
        return std::nullopt;
    }
    std::string_view rest = stat.substr(close + 1);
    for (int i = 3;; ++i) {
        const auto begin = rest.find_first_not_of(' ');
        if (begin == std::string_view::npos) {
            return std::nullopt;
        }
        rest.remove_prefix(begin);
        const auto end = rest.find(' ');
        if (i == field) {
            return rest.substr(0, end);
        }
        if (end == std::string_view::npos) {
            return std::nullopt;
        }
        rest.remove_prefix(end);
    }
}

} // namespace

ProcessId self() {
    const pid_t pid = getpid();
    return ProcessId{.pid = pid, .start = start_time(pid).value_or(0)};
}

std::optional<std::uint64_t> start_time(pid_t pid) {
    if (pid <= 0) {
        return std::nullopt;
    }
    const auto stat = read_stat(pid);
    if (!stat) {
        return std::nullopt;
    }
    const auto state = stat_field(*stat, 3);
    if (!state || *state == "Z" || *state == "X") {
        return std::nullopt;
    }
    const auto field = stat_field(*stat, 22);
    if (!field) {
        return std::nullopt;
    }
    std::uint64_t start = 0;
    const auto [ptr, ec] = std::from_chars(field->data(), field->data() + field->size(), start);
    if (ec != std::errc{}) {
        return std::nullopt;
    }
    return start;
}

bool alive(const ProcessId& id) {
    const auto start = start_time(id.pid);
    return start && (id.start == 0 || *start == id.start);
}

std::optional<TimePoint> boot_time(const std::filesystem::path& stat) {
    // btime sits after the per-CPU lines and the interrupt counts: far in on a big machine. All of
    // it, then: a cut file would leave the boot unknown.
    std::ifstream in(stat, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    if (in.bad()) {
        return std::nullopt;
    }
    constexpr std::string_view kKey = "btime ";
    const std::string_view all = text;
    auto at = all.starts_with(kKey) ? 0 : all.find("\nbtime ");
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    at += all.starts_with(kKey) ? kKey.size() : kKey.size() + 1;
    const auto digits = all.substr(at);
    std::int64_t seconds = 0;
    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), seconds);
    if (ec != std::errc{} || seconds <= 0) {
        return std::nullopt;
    }
    return TimePoint{std::chrono::seconds{seconds}};
}

std::string hostname() {
    std::array<char, 256> name{};
    if (gethostname(name.data(), name.size() - 1) != 0) {
        return "localhost";
    }
    return {name.data()};
}

} // namespace lol::store
