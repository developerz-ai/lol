#pragma once
// Whether this kernel's statx gives a mount id (Linux 5.8): without one lol cannot prove a
// scratchpad is on its parent's mount, so it empties none (docs/idea/07-storage.md § The
// scratchpad). A test of a deletion expects what the kernel allows.
#include "lol/config/fd.hpp"
#include "lol/config/scratchpad.hpp"

#include <fcntl.h>

namespace lol::test {

inline bool kernel_gives_mount_ids() {
    const config::Fd root{::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    return (config::mount_id(root.get()).mask & config::kStatxMntId) != 0;
}

} // namespace lol::test
