#include "lol/app/input.hpp"

#include "lol/simd/utf8.hpp"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <format>
#include <system_error>
#include <utility>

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

Utf8Text as_utf8(std::string text) {
    const auto before = text.size();
    auto valid = simd::valid_utf8(std::move(text));
    // Each replaced byte grows by two (U+FFFD is three), so a changed text is a longer one.
    const bool replaced = valid.size() != before;
    return {.text = std::move(valid), .replaced = replaced};
}

namespace {

// Until stdin has something to read (its end and an error count), however long that takes.
void await_stdin(std::function<void()>& waiting) {
    const auto patience = std::chrono::duration_cast<std::chrono::milliseconds>(kStdinPatience);
    const auto until = std::chrono::steady_clock::now() + patience;
    for (;;) {
        const auto left =
            std::chrono::ceil<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        if (waiting && left.count() <= 0) {
            std::exchange(waiting, nullptr)();
        }
        pollfd in{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
        const auto n = ::poll(&in, 1, waiting ? static_cast<int>(left.count()) : -1);
        if (n > 0 || (n < 0 && errno != EINTR)) {
            return; // read() says what is wrong
        }
    }
}

} // namespace

std::expected<std::string, std::string> read_piped_stdin(std::size_t max_bytes,
                                                         const std::function<void()>& waiting) {
    if (::isatty(STDIN_FILENO) != 0) {
        return std::string{};
    }
    std::string out;
    if (const auto flags = ::fcntl(STDIN_FILENO, F_GETFL);
        flags >= 0 && (flags & O_ACCMODE) == O_WRONLY) {
        return out; // no input will come, and poll() would wait for it
    }
    std::array<char, 65536> buf{};
    auto not_told = waiting;
    while (true) {
        await_stdin(not_told);
        const auto n = ::read(STDIN_FILENO, buf.data(), buf.size());
        if (n == 0) {
            return out;
        }
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) {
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
