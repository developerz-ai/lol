#include "lol/app/lock_dir.hpp"

#include "lol/app/log.hpp"

#include <fcntl.h>
#include <sys/file.h>

#include <cerrno>
#include <system_error>

namespace lol::app {

tools::UniqueFd lock_dir(const std::filesystem::path& dir) {
    tools::UniqueFd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!fd && errno == ENOENT) {
        return fd; // nor anything in it
    }
    int locked = fd ? ::flock(fd.get(), LOCK_EX) : -1;
    while (locked != 0 && errno == EINTR) {
        locked = ::flock(fd.get(), LOCK_EX);
    }
    if (locked != 0) {
        log::warn("cannot lock {}: {}", dir.string(), std::generic_category().message(errno));
    }
    return fd;
}

} // namespace lol::app
