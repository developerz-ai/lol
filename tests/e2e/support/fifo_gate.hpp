#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <thread>

namespace lol::test {

// A background command that must end only when a test says so reads a fifo (`cat <fifo>`): a
// fixed `sleep` can end inside the wrong run under load.

// Opens the fifo's writing end and writes one line, giving up after `within`: when the command
// that reads it has ended first, a plain open would block the test for good.
inline bool release_fifo(const std::filesystem::path& fifo,
                         std::chrono::milliseconds within = std::chrono::seconds{20}) {
    const auto end = std::chrono::steady_clock::now() + within;
    for (;;) {
        const int fd = ::open(fifo.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            const bool wrote = ::write(fd, "\n", 1) == 1;
            ::close(fd);
            return wrote;
        }
        if (errno != ENXIO || std::chrono::steady_clock::now() >= end) {
            return false; // ENXIO: no reader yet
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
}

} // namespace lol::test
