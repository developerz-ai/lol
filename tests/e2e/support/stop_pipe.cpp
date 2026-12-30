#include "stop_pipe.hpp"

#include "lol/os/process.hpp"

#include <fcntl.h>

#include <array>
#include <cerrno>
#include <system_error>

namespace lol::e2e {

StopPipe::StopPipe() {
    std::array<int, 2> ends{-1, -1};
    if (os::pipe2(ends.data(), O_CLOEXEC) != 0) {
        throw std::system_error(errno, std::generic_category(), "pipe2");
    }
    read_ = os::Fd{ends[0]};
    write_ = os::Fd{ends[1]};
}

} // namespace lol::e2e
