#pragma once

#include "lol/os/fd.hpp"
#include "lol/os/process.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <system_error>

namespace lol::e2e {

// Ends threads that wait in poll(2): each polls fd() beside its own descriptor.
class StopPipe {
public:
    StopPipe() {
        std::array<int, 2> ends{-1, -1};
        if (os::pipe2(ends.data(), O_CLOEXEC) != 0) {
            throw std::system_error(errno, std::generic_category(), "pipe2");
        }
        read_ = os::Fd{ends[0]};
        write_ = os::Fd{ends[1]};
    }

    // Readable from stop() on: nobody reads the byte.
    [[nodiscard]] int fd() const { return read_.get(); }

    // A byte, not only the end of the pipe: on macOS a process that another thread forks while the
    // pipe is made can hold a copy of its other side.
    void stop() {
        if (::write(write_.get(), "x", 1) != 1) {
            write_.reset();
        }
    }

private:
    os::Fd read_;
    os::Fd write_;
};

} // namespace lol::e2e
