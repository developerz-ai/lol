#include "lol/app/input.hpp"

#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <format>
#include <system_error>

namespace lol::app {

std::string with_stdin(std::string_view prompt, std::string_view piped) {
    if (piped.empty()) {
        return std::string{prompt};
    }
    const std::string_view nl = piped.ends_with('\n') ? "" : "\n";
    if (prompt.empty()) {
        return std::format("<stdin>\n{}{}</stdin>", piped, nl);
    }
    return std::format("{}\n\n<stdin>\n{}{}</stdin>", prompt, piped, nl);
}

std::expected<std::string, std::string> read_piped_stdin(std::size_t max_bytes) {
    if (::isatty(STDIN_FILENO) != 0) {
        return std::string{};
    }
    std::string out;
    std::array<char, 65536> buf{};
    while (true) {
        const auto n = ::read(STDIN_FILENO, buf.data(), buf.size());
        if (n == 0) {
            return out;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EBADF) {
                return out; // stdin closed by the caller: no input
            }
            return std::unexpected(
                std::format("reading stdin: {}", std::generic_category().message(errno)));
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
        if (out.size() > max_bytes) {
            return std::unexpected(std::format(
                "stdin is over {} MB; save it to a file and name the path in the prompt",
                max_bytes / (std::size_t{1024} * 1024)));
        }
    }
}

} // namespace lol::app
