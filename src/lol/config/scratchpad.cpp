#include "lol/config/scratchpad.hpp"

#include "lol/config/project.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <random>
#include <string_view>
#include <system_error>

namespace lol::config {

namespace fs = std::filesystem;

namespace {

constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

std::string errno_text(const fs::path& path) {
    return std::format("{}: {}", path.string(), std::generic_category().message(errno));
}

// Makes `name` in `at` 0700 whatever the umask: mkdirat takes the umask's bits off, fchmodat
// puts them back. fchmodat follows a symlink, so `at` must be a directory where nobody else can
// rename or replace our new entry in between: ours and 0700, or (lol-<uid>) a tmp that
// trusted_tmp proved. errno is mkdirat's (EEXIST: it was there).
bool make_private_at(int at, const char* name) {
    return ::mkdirat(at, name, 0700) == 0 && ::fchmodat(at, name, 0700, 0) == 0;
}

// `name` under `at` opened, when it is a directory of this user's and not a symlink. One open to
// group or others is closed (`close`) or refused.
std::expected<Fd, std::string> own_dir_at(int at, const fs::path& name, bool close) {
    Fd fd{::openat(at, name.c_str(), kDirFlags)};
    if (!fd) {
        return std::unexpected(
            errno == ELOOP || errno == ENOTDIR
                ? std::format("{} is a symlink or not a directory", name.string())
                : errno_text(name));
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) {
        return std::unexpected(errno_text(name));
    }
    if (st.st_uid != ::geteuid()) {
        return std::unexpected(std::format("{} belongs to another user", name.string()));
    }
    if ((st.st_mode & 077) != 0 && (!close || ::fchmod(fd.get(), 0700) != 0)) {
        return std::unexpected(std::format("{} is open to others", name.string()));
    }
    return fd;
}

// Whether nobody but root and this user can rename or replace an entry in `tmp`: it and every
// directory above it up to `/` is a real directory, root's or ours, and sticky (as /tmp is) or
// closed to group and others.
std::expected<void, std::string> trusted_tmp(const fs::path& tmp) {
    for (fs::path at = tmp;; at = at.parent_path()) {
        struct stat st{};
        if (::lstat(at.c_str(), &st) != 0) {
            return std::unexpected(errno_text(at));
        }
        if (!S_ISDIR(st.st_mode) || (st.st_uid != 0 && st.st_uid != ::geteuid()) ||
            ((st.st_mode & S_ISVTX) == 0 && (st.st_mode & 022) != 0)) {
            return std::unexpected(std::format(
                "{} is not a directory only root or you can change entries in", at.string()));
        }
        if (at == at.parent_path()) {
            return {};
        }
    }
}

// Both levels of the root, made when missing, in a tmp trusted_tmp proved.
std::expected<Fd, std::string> pads_dir(const fs::path& root) {
    const auto tmp = root.parent_path().parent_path();
    if (auto trusted = trusted_tmp(tmp); !trusted) {
        return std::unexpected(std::move(trusted.error()));
    }
    const Fd top{::open(tmp.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    if (!top) {
        return std::unexpected(errno_text(tmp));
    }
    const auto base_name = root.parent_path().filename();
    if (!make_private_at(top.get(), base_name.c_str()) && errno != EEXIST) {
        return std::unexpected(errno_text(root.parent_path()));
    }
    auto base = own_dir_at(top.get(), base_name, true);
    if (!base) {
        return base;
    }
    if (!make_private_at(base->get(), root.filename().c_str()) && errno != EEXIST) {
        return std::unexpected(errno_text(root));
    }
    return own_dir_at(base->get(), root.filename(), true);
}

// mkdtemp's six characters, drawn for a name made with mkdirat under an fd (mkdtemp takes a path).
std::string suffix() {
    constexpr std::string_view kChars =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::random_device random;
    std::uniform_int_distribution<std::size_t> pick(0, kChars.size() - 1);
    std::string out(6, '0');
    for (char& c : out) {
        c = kChars[pick(random)];
    }
    return out;
}

// The kernel's `linux_dirent64` (u64 ino, s64 off, u16 reclen, u8 type, name) and `struct statx`
// at their fixed ABI offsets: musl declares neither `struct dirent64` nor (before 1.2.5) statx,
// and <linux/stat.h> clashes with libc's. Read through memcpy, never a cast.
constexpr std::size_t kReclenAt = 16;
constexpr std::size_t kNameAt = 19;
constexpr std::size_t kStatxSize = 256;
constexpr std::size_t kMaskAt = 0;
constexpr std::size_t kMntIdAt = 144;
constexpr unsigned kEmptyPath = 0x1000; // AT_EMPTY_PATH

template <typename T>
T field(const char* at) {
    T value{};
    std::memcpy(&value, at, sizeof value);
    return value;
}

// Empties the directory `top` (on mount `mount`) is open on, never through a symlink nor into
// another mount: each entry is unlinked, a directory emptied first and then removed. Iterative:
// `walk` holds the directories above the one being emptied, so its depth is the caller's room,
// not the stack's. A directory is read in passes from its start, again after each pass that
// removed something (a removal may move the offsets of what is left: tmpfs before 6.6), so each
// pass removes something or is the last. Its first `skip` subdirectories would not go: they are
// not entered again. What cannot go (deeper, another mount, busy) stays and is counted.
std::size_t empty_dir(int top, const MountId& mount, std::span<DirLevel> walk) noexcept {
    alignas(8) std::array<char, 2048> buf{};
    std::size_t depth = 0;
    int dir = top;
    std::size_t skip = 0;
    std::size_t carried = 0;
    for (;;) {
        bool down = false;
        bool removed = false;
        std::size_t left = 0;
        std::size_t subdirs = 0;
        (void)::lseek(dir, 0, SEEK_SET);
        for (long n = 0;
             !down && (n = ::syscall(SYS_getdents64, dir, buf.data(), buf.size())) > 0;) {
            for (std::size_t at = 0; !down && at < static_cast<std::size_t>(n);) {
                const char* name = buf.data() + at + kNameAt;
                at += field<unsigned short>(buf.data() + at + kReclenAt);
                const std::string_view view(name);
                if (view == "." || view == "..") {
                    continue;
                }
                if (::unlinkat(dir, name, 0) == 0) {
                    removed = true;
                    continue;
                }
                const bool subdir = errno == EISDIR;
                int sub = !subdir || subdirs++ < skip || depth == walk.size()
                              ? -1
                              : ::openat(dir, name, kDirFlags);
                // The proof is of what was opened: a mount put there after any check by name
                // is what the fd is on.
                if (sub >= 0 && !same_mount(mount_id(sub), mount)) {
                    (void)::close(sub);
                    sub = -1;
                }
                if (sub < 0) {
                    ++left;
                    continue;
                }
                walk[depth++] = {.fd = dir, .skip = skip, .carried = carried, .at = subdirs};
                std::memcpy(walk[depth - 1].name.data(), name, view.size() + 1);
                dir = sub;
                skip = 0;
                carried = 0;
                down = true;
            }
        }
        if (down || removed) {
            continue;
        }
        const std::size_t stayed = carried + left;
        if (depth == 0) {
            return stayed;
        }
        (void)::close(dir);
        const DirLevel& up = walk[--depth];
        dir = up.fd;
        // Gone: the subdirectories after it move up one. Stayed: it is not entered again.
        const bool gone = ::unlinkat(dir, up.name.data(), AT_REMOVEDIR) == 0;
        skip = gone ? up.at - 1 : up.at;
        carried = up.carried + (gone ? 0 : stayed);
    }
}

} // namespace

fs::path scratchpads_root(const fs::path& tmp) {
    return tmp / std::format("lol-{}", ::geteuid()) / "scratchpad";
}

std::string scratchpad_name(std::int64_t session, const fs::path& lol_dir) {
    return std::format("{}-{}", path_hash(lol_dir), session);
}

Fd open_scratchpads(const fs::path& root) {
    auto base = own_dir_at(AT_FDCWD, root.parent_path(), false);
    if (!base) {
        return {};
    }
    auto pads = own_dir_at(base->get(), root.filename(), false);
    return pads ? std::move(*pads) : Fd{};
}

MountId mount_id(int fd) noexcept {
    alignas(8) std::array<char, kStatxSize> buf{};
    if (::syscall(SYS_statx, fd, "", kEmptyPath, kStatxMntId, buf.data()) != 0) {
        return {};
    }
    return {.mask = field<std::uint32_t>(&buf[kMaskAt]),
            .id = field<std::uint64_t>(&buf[kMntIdAt])};
}

std::size_t remove_dir(int at, const char* name, int dir, std::span<DirLevel> walk) noexcept {
    struct stat st{};
    const MountId mount = mount_id(dir);
    if (::fstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid() ||
        !same_mount(mount, mount_id(at))) {
        return 1;
    }
    const std::size_t left = empty_dir(dir, mount, walk);
    struct stat named{};
    if (::fstatat(at, name, &named, AT_SYMLINK_NOFOLLOW) == 0 && named.st_dev == st.st_dev &&
        named.st_ino == st.st_ino && ::unlinkat(at, name, AT_REMOVEDIR) == 0) {
        return left;
    }
    return left + 1;
}

std::expected<Scratchpad, Error> Scratchpad::open(const fs::path& root, const std::string& name) {
    const auto fail = [](std::string why) {
        return std::unexpected(Error{.code = Code::io,
                                     .message = std::move(why),
                                     .fix = "make /tmp/lol-<uid> a directory of yours"});
    };
    auto pads = pads_dir(root);
    if (!pads) {
        return fail(std::move(pads.error()));
    }
    // A name nobody had: a resume, a sweep or a guard never shares this directory.
    for (int tries = 0; tries < 100; ++tries) {
        const auto unique = std::format("{}-{}", name, suffix());
        if (!make_private_at(pads->get(), unique.c_str())) {
            if (errno == EEXIST) {
                continue;
            }
            return fail(errno_text(root / unique));
        }
        Fd dir{::openat(pads->get(), unique.c_str(), kDirFlags)};
        if (!dir) {
            return fail(errno_text(root / unique));
        }
        return Scratchpad(std::move(*pads), std::move(dir), root / unique);
    }
    return fail(std::format("{}: no free name for {}", root.string(), name));
}

Scratchpad::~Scratchpad() {
    if (dir_) {
        // What stays (deeper, another mount) is the daily sweep's, which says so.
        std::array<DirLevel, kExitDepth> walk{};
        (void)remove_dir(root_.get(), path_.filename().c_str(), dir_.get(), walk);
    }
}

} // namespace lol::config
