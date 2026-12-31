#pragma once

#include "lol/os/fd.hpp"

#include <unistd.h>

namespace lol::e2e {

// Ends threads that wait in poll(2): each polls fd() beside its own descriptor.
class StopPipe {
public:
    StopPipe();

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
