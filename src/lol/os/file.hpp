#pragma once

// What lol asks of a file system, once per platform: file_linux.cpp and file_macos.cpp. See
// process.hpp for the rule.

#include "lol/os/fd.hpp"

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <optional>
#include <span>
#include <system_error>

namespace lol::os {

// The real path of what `fd` is open on; empty with `ec` set when the kernel does not say.
[[nodiscard]] std::filesystem::path path_of(int fd, std::error_code& ec);

// Swaps the files at two names in one step. False: errno; EINVAL or ENOSYS when the file system or
// the kernel knows no swap, so no later try will do better.
[[nodiscard]] bool swap_files(const std::filesystem::path& a,
                              const std::filesystem::path& b) noexcept;

// Writes out everything unwritten of the file system `fd` is on. Not 0: errno.
[[nodiscard]] int sync_file_system(int fd) noexcept;

// Whether sync_file_system tells of a write that failed; without it only an fsync per file does.
[[nodiscard]] bool sync_file_system_reports_errors() noexcept;

// Best effort, as `cp -p` does: `to` gets the extended attributes and the ACL of the file `from`
// (itself, when it is a symlink). What the file system or the user may not set is left out.
void copy_attributes(const std::filesystem::path& from, int to) noexcept;

// When the file at `p` itself (not what a link points to) was made; nobody can set that. nullopt:
// the file system does not say.
[[nodiscard]] std::optional<timespec> born(const std::filesystem::path& p) noexcept;

// Opens the directory `rel` below the one `top` is open on ("": that one), never through a symlink,
// into another mount or above it. -1: errno.
[[nodiscard]] int open_below(int top, const std::filesystem::path& rel);

// The mount of what `fd` is open on, never of a name that could change under a check; nullopt: the
// kernel does not say. Async-signal-safe.
[[nodiscard]] std::optional<std::uint64_t> mount_id(int fd) noexcept;

// --- a directory's entries, without an allocation ----------------------------------------------

// errno of unlink(2) for a directory. macOS gives it for a file it will not delete too.
#if defined(__APPLE__)
inline constexpr int kUnlinkedDirectory = EPERM;
#else
inline constexpr int kUnlinkedDirectory = EISDIR;
#endif

// How a file is mapped to be read. Reading past the end of one that shrank since is a SIGBUS, on
// macOS only when it is shared: a private mapping goes on showing what was there.
#if defined(__APPLE__)
inline constexpr int kMapToRead = MAP_SHARED;
#else
inline constexpr int kMapToRead = MAP_PRIVATE;
#endif

// Reads the next entries of the directory `dir` is open on into `buf` (8-byte aligned, 2 KiB or
// more): the bytes read, 0 at the end, -1 on an error. lseek(dir, 0, SEEK_SET) starts again.
// Async-signal-safe: readdir allocates.
[[nodiscard]] long read_entries(int dir, std::span<char> buf) noexcept;

struct Entry {
    const char* name;   // ends in a NUL; `.` and `..` may be among them
    unsigned char type; // DT_DIR, DT_REG and the like (<dirent.h>), DT_UNKNOWN when not told
    std::size_t next;   // where the one after it starts
};

// The entry at `at` of what read_entries read.
[[nodiscard]] Entry entry_at(const char* buf, std::size_t at) noexcept;

// --- one directory, held while it is looked at and changed ---------------------------------------

// What is looked at is what is changed, whatever its name comes to mean, and a directory its owner
// may not read is one too.
class HeldDir {
public:
    // `path`, its symlinks followed; ENOENT, ENOTDIR and the like through error().
    explicit HeldDir(const std::filesystem::path& path) noexcept;

    [[nodiscard]] int error() const noexcept { return error_; } // 0: held

    [[nodiscard]] const struct stat& stat() const noexcept { return stat_; }

    [[nodiscard]] std::error_code chmod(mode_t mode) const;

private:
    Fd fd_; // macOS needs none
    int error_ = 0;
    struct stat stat_{};
};

} // namespace lol::os
