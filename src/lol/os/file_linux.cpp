#include "lol/os/file.hpp"

#if defined(__linux__)

#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <array>
#include <charconv>
#include <cstring>
#include <format>
#include <string>

namespace lol::os {

namespace fs = std::filesystem;

namespace {

// The kernel's `linux_dirent64` (u64 ino, s64 off, u16 reclen, u8 type, name) and `struct statx`
// at their fixed ABI offsets: musl declares neither `struct dirent64` nor (before 1.2.5) statx,
// and <linux/stat.h> clashes with libc's. Read through memcpy, never a cast.
constexpr std::size_t kReclenAt = 16;
constexpr std::size_t kTypeAt = 18;
constexpr std::size_t kNameAt = 19;
constexpr std::size_t kStatxSize = 256;
constexpr std::size_t kMaskAt = 0;
constexpr std::size_t kBirthAt = 80;
constexpr std::size_t kMntIdAt = 144;
constexpr unsigned kBirth = 0x800;      // STATX_BTIME
constexpr unsigned kMountId = 0x1000;   // STATX_MNT_ID, since Linux 5.8
constexpr unsigned kEmptyPath = 0x1000; // AT_EMPTY_PATH

template <typename T>
T field(const char* at) noexcept {
    T value{};
    std::memcpy(&value, at, sizeof value);
    return value;
}

} // namespace

fs::path path_of(int fd, std::error_code& ec) {
    return fs::read_symlink(std::format("/proc/self/fd/{}", fd), ec);
}

bool swap_files(const fs::path& a, const fs::path& b) noexcept {
    // The system call itself: not every libc has a function for it.
    constexpr unsigned kExchange = 1U << 1; // RENAME_EXCHANGE
    return ::syscall(SYS_renameat2, AT_FDCWD, a.c_str(), AT_FDCWD, b.c_str(), kExchange) == 0;
}

int sync_file_system(int fd) noexcept {
    return ::syncfs(fd);
}

// Since Linux 5.8.
bool sync_file_system_reports_errors() noexcept {
    static const bool reports = [] {
        struct utsname u{};
        if (::uname(&u) != 0) {
            return false;
        }
        const char* const release = u.release;
        const char* const end = release + std::strlen(release);
        int major = 0;
        int minor = 0;
        const auto [dot, bad] = std::from_chars(release, end, major);
        if (bad != std::errc{} || dot == end || *dot != '.' ||
            std::from_chars(dot + 1, end, minor).ec != std::errc{}) {
            return false;
        }
        return major > 5 || (major == 5 && minor >= 8);
    }();
    return reports;
}

// The ACL is one of the attributes (`system.posix_acl_access`).
void copy_attributes(const fs::path& from, int to) noexcept {
    std::array<char, 4096> names{};
    const auto listed = ::llistxattr(from.c_str(), names.data(), names.size());
    if (listed <= 0) {
        return;
    }
    std::array<char, 4096> value{};
    for (std::size_t at = 0; at < static_cast<std::size_t>(listed);) {
        const char* name = names.data() + at;
        at += std::strlen(name) + 1;
        const auto n = ::lgetxattr(from.c_str(), name, value.data(), value.size());
        if (n >= 0) {
            static_cast<void>(::fsetxattr(to, name, value.data(), static_cast<std::size_t>(n), 0));
        }
    }
}

std::optional<timespec> born(const fs::path& p) noexcept {
    alignas(8) std::array<char, kStatxSize> buf{};
    if (::syscall(SYS_statx, AT_FDCWD, p.c_str(), AT_SYMLINK_NOFOLLOW, kBirth, buf.data()) != 0 ||
        (field<std::uint32_t>(&buf[kMaskAt]) & kBirth) == 0) {
        return std::nullopt;
    }
    return timespec{
        .tv_sec = field<std::int64_t>(&buf[kBirthAt]),
        .tv_nsec = field<std::uint32_t>(&buf[kBirthAt + sizeof(std::int64_t)]),
    };
}

int open_below(int top, const fs::path& rel) {
    // <linux/openat2.h>, which not every libc's headers come with; the number is every
    // architecture's. Linux 5.6.
    constexpr long kOpenat2 = 437;
    constexpr std::uint64_t kNoMounts = 0x01;
    constexpr std::uint64_t kNoLinks = 0x04;
    constexpr std::uint64_t kBeneath = 0x08;

    struct How {
        std::uint64_t flags;
        std::uint64_t mode;
        std::uint64_t resolve;
    };

    const How how{.flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC,
                  .mode = 0,
                  .resolve = kNoMounts | kNoLinks | kBeneath};
    const auto path = rel.empty() ? std::string{"."} : rel.string();
    return static_cast<int>(::syscall(kOpenat2, top, path.c_str(), &how, sizeof how));
}

std::optional<std::uint64_t> mount_id(int fd) noexcept {
    alignas(8) std::array<char, kStatxSize> buf{};
    if (::syscall(SYS_statx, fd, "", kEmptyPath, kMountId, buf.data()) != 0 ||
        (field<std::uint32_t>(&buf[kMaskAt]) & kMountId) == 0) {
        return std::nullopt;
    }
    return field<std::uint64_t>(&buf[kMntIdAt]);
}

long read_entries(int dir, std::span<char> buf) noexcept {
    return ::syscall(SYS_getdents64, dir, buf.data(), buf.size());
}

Entry entry_at(const char* buf, std::size_t at) noexcept {
    return {.name = buf + at + kNameAt,
            .type = field<unsigned char>(buf + at + kTypeAt),
            .next = at + field<unsigned short>(buf + at + kReclenAt)};
}

HeldDir::HeldDir(const fs::path& path) noexcept
    // O_PATH, because a directory its owner cannot list can still be open to others.
    : fd_{::open(path.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC)} {
    if (!fd_ || ::fstat(fd_.get(), &stat_) != 0) {
        error_ = errno;
    }
}

std::error_code HeldDir::chmod(mode_t mode) const {
    // fchmod refuses an O_PATH descriptor; its name in /proc is the same directory.
    const auto self = std::format("/proc/self/fd/{}", fd_.get());
    return ::chmod(self.c_str(), mode) == 0 ? std::error_code{}
                                            : std::error_code{errno, std::generic_category()};
}

} // namespace lol::os

#endif
