#pragma once
// Whether this kernel's statx gives a mount id (Linux 5.8): without one lol cannot prove a
// scratchpad is on its parent's mount, so it empties none (docs/idea/07-storage.md § The
// scratchpad). A test of a deletion expects what the kernel allows.
//
// Asked of the kernel through libc, never through lol's own `config::mount_id`: a regression
// there must fail the deletion tests, not pass them as "an old kernel".
#include <fcntl.h>
#include <sys/stat.h>

#include <cstdint>

namespace lol::test {

inline bool kernel_gives_mount_ids() {
#if defined(__APPLE__)
    return true; // fstatfs always says which file system
#else
    constexpr std::uint32_t kMntId = 0x1000; // STATX_MNT_ID, absent from older headers
    struct statx sx{};
    return ::statx(AT_FDCWD, "/", AT_SYMLINK_NOFOLLOW, kMntId, &sx) == 0 &&
           (sx.stx_mask & kMntId) != 0;
#endif
}

} // namespace lol::test
