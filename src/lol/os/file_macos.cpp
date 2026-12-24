#include "lol/os/file.hpp"

#if defined(__APPLE__)

#include "lol/os/fd.hpp"

#include <copyfile.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/vnode.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>

namespace lol::os {

namespace fs = std::filesystem;

fs::path path_of(int fd, std::error_code& ec) {
    std::array<char, PATH_MAX> buf{};
    if (::fcntl(fd, F_GETPATH, buf.data()) != 0) {
        ec = {errno, std::generic_category()};
        return {};
    }
    ec.clear();
    return buf.data();
}

bool swap_files(const fs::path& a, const fs::path& b) noexcept {
    if (::renamex_np(a.c_str(), b.c_str(), RENAME_SWAP) == 0) {
        return true;
    }
    if (errno == ENOTSUP) { // how a file system without a swap says it here
        errno = EINVAL;
    }
    return false;
}

int sync_file_system(int fd) noexcept {
    return ::fsync_volume_np(fd, SYNC_VOLUME_WAIT);
}

bool sync_file_system_reports_errors() noexcept {
    return false; // Apple does not say that it does
}

void copy_attributes(const fs::path& from, int to) noexcept {
    const Fd file{::open(from.c_str(), O_RDONLY | O_SYMLINK | O_CLOEXEC)};
    if (file) {
        (void)::fcopyfile(file.get(), to, nullptr, COPYFILE_XATTR | COPYFILE_ACL);
    }
}

std::optional<timespec> born(const fs::path& p) noexcept {
    struct stat st{};
    // A file system that keeps no such time gives 0 or -1 here.
    return ::lstat(p.c_str(), &st) == 0 && st.st_birthtimespec.tv_sec > 0
               ? std::optional{st.st_birthtimespec}
               : std::nullopt;
}

int open_below(int top, const fs::path& rel) {
    constexpr int kFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    const auto mount = mount_id(top);
    Fd at{::openat(top, ".", kFlags)};
    for (const auto& part : rel) { // one name at a time: no call here refuses all three at once
        if (part.empty() || part == ".") {
            continue;
        }
        if (part == ".." || part == "/") {
            errno = EXDEV;
            return -1;
        }
        at = Fd{at ? ::openat(at.get(), part.c_str(), kFlags) : -1};
        if (at && (!mount || mount_id(at.get()) != mount)) {
            errno = EXDEV;
            return -1;
        }
    }
    return at.release();
}

std::optional<std::uint64_t> mount_id(int fd) noexcept {
    struct statfs st{};
    if (::fstatfs(fd, &st) != 0) {
        return std::nullopt;
    }
    std::uint64_t id = 0;
    static_assert(sizeof id == sizeof st.f_fsid);
    std::memcpy(&id, &st.f_fsid, sizeof id);
    return id;
}

namespace {

// What getattrlistbulk writes for each entry when it is asked for its name and type: the entry's
// length, the set of attributes it could give, where the name is, counted from the reference
// itself, and the type.
constexpr std::size_t kSetAt = sizeof(std::uint32_t);
constexpr std::size_t kNameRefAt = kSetAt + sizeof(attribute_set_t);
constexpr std::size_t kTypeAt = kNameRefAt + sizeof(attrreference_t);

template <typename T>
T field(const char* at) noexcept {
    T value{};
    std::memcpy(&value, at, sizeof value);
    return value;
}

} // namespace

long read_entries(int dir, std::span<char> buf) noexcept {
    attrlist wanted{};
    wanted.bitmapcount = ATTR_BIT_MAP_COUNT;
    wanted.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_OBJTYPE;
    const int count = ::getattrlistbulk(dir, &wanted, buf.data(), buf.size(), 0);
    if (count <= 0) {
        return count;
    }
    std::size_t bytes = 0;
    for (int k = 0; k < count; ++k) {
        bytes = entry_at(buf.data(), bytes).next;
    }
    return static_cast<long>(bytes);
}

Entry entry_at(const char* buf, std::size_t at) noexcept {
    const char* ref = buf + at + kNameRefAt;
    unsigned char type = DT_UNKNOWN;
    if ((field<attribute_set_t>(buf + at + kSetAt).commonattr & ATTR_CMN_OBJTYPE) != 0) {
        switch (field<fsobj_type_t>(buf + at + kTypeAt)) {
        case VDIR:
            type = DT_DIR;
            break;
        case VREG:
            type = DT_REG;
            break;
        case VLNK:
            type = DT_LNK;
            break;
        default: // a socket and the like, or none: whoever needs it asks
            break;
        }
    }
    return {.name = ref + field<attrreference_t>(ref).attr_dataoffset,
            .type = type,
            .next = at + field<std::uint32_t>(buf + at)};
}

HeldDir::HeldDir(const fs::path& path) noexcept {
    if (::stat(path.c_str(), &stat_) != 0) {
        error_ = errno;
    } else if (!S_ISDIR(stat_.st_mode)) {
        error_ = ENOTDIR;
    }
}

std::error_code HeldDir::chmod(mode_t mode) const {
    // By device and inode, which APFS never gives to another file: the same directory, whatever is
    // at its path now, and no descriptor needed, which one its owner may not read would refuse.
    const auto self = std::format("/.vol/{}/{}", stat_.st_dev, stat_.st_ino);
    return ::chmod(self.c_str(), mode) == 0 ? std::error_code{}
                                            : std::error_code{errno, std::generic_category()};
}

} // namespace lol::os

#endif
