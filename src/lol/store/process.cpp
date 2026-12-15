#include "lol/store/process.hpp"

#include <unistd.h>

#include <array>
#include <charconv>
#include <fstream>
#include <iterator>
#include <string_view>

namespace lol::store {

namespace {

std::optional<std::string> read_stat(pid_t pid) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
    if (!in) {
        return std::nullopt;
    }
    return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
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

std::string hostname() {
    std::array<char, 256> name{};
    if (gethostname(name.data(), name.size() - 1) != 0) {
        return "localhost";
    }
    return {name.data()};
}

} // namespace lol::store
