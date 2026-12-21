#include "lol/config/scratchpad.hpp"

#include "lol/config/project.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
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
// rename or replace our new entry in between: ours and 0700, or (lol-<uid>) a $TMPDIR that
// pads_dir checked is sticky or closed to group and others. errno is mkdirat's (EEXIST: it was
// there).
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

// Both levels of the root, made when missing, in a $TMPDIR where another user cannot swap our
// entry between mkdirat and fchmodat: sticky (/tmp), or writable by its owner alone.
std::expected<Fd, std::string> pads_dir(const fs::path& root) {
    const auto tmp = root.parent_path().parent_path();
    const Fd top{::open(tmp.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    struct stat st{};
    if (!top || ::fstat(top.get(), &st) != 0) {
        return std::unexpected(errno_text(tmp));
    }
    if ((st.st_mode & S_ISVTX) == 0 && (st.st_mode & 022) != 0) {
        return std::unexpected(
            std::format("{} is writable by others and not sticky", tmp.string()));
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
constexpr std::size_t kOffAt = 8;
constexpr std::size_t kReclenAt = 16;
constexpr std::size_t kNameAt = 19;
constexpr std::size_t kStatxSize = 256;
constexpr std::size_t kAttributesAt = 8;
constexpr std::size_t kAttributesMaskAt = 56;
constexpr std::size_t kDevMajorAt = 136;
constexpr std::size_t kDevMinorAt = 140;
constexpr std::uint64_t kMountRoot = 0x2000; // STATX_ATTR_MOUNT_ROOT
constexpr unsigned kNoAutomount = 0x800;     // AT_NO_AUTOMOUNT
constexpr unsigned kEmptyPath = 0x1000;      // AT_EMPTY_PATH

template <typename T>
T field(const char* at) {
    T value{};
    std::memcpy(&value, at, sizeof value);
    return value;
}

struct MountOf {
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    bool root = false;
};

// The raw syscall: async-signal-safe, and there on musl.
bool mount_of(int dir, const char* name, unsigned flags, MountOf& out) noexcept {
    alignas(8) std::array<char, kStatxSize> buf{};
    if (::syscall(
            SYS_statx, dir, name, flags | AT_SYMLINK_NOFOLLOW | kNoAutomount, 0U, buf.data()) !=
        0) {
        return false;
    }
    const auto known = field<std::uint64_t>(&buf[kAttributesMaskAt]);
    out = {.major = field<std::uint32_t>(&buf[kDevMajorAt]),
           .minor = field<std::uint32_t>(&buf[kDevMinorAt]),
           .root = (known & field<std::uint64_t>(&buf[kAttributesAt]) & kMountRoot) != 0};
    return true;
}

// Empties the directory `top` is open on, never through a symlink nor into another mount: each
// entry is unlinked, a directory emptied first and then removed. Iterative: `walk` holds the
// directories above the one being emptied, so its depth is the caller's room, not the stack's.
// What cannot go (deeper, another mount, busy) stays and is counted.
std::size_t empty_dir(int top, std::span<DirLevel> walk) noexcept {
    alignas(8) std::array<char, 2048> buf{};
    std::size_t left = 0;
    std::size_t depth = 0;
    int dir = top;
    long long from = 0;
    for (;;) {
        bool down = false;
        (void)::lseek(dir, from, SEEK_SET);
        for (long n = 0;
             !down && (n = ::syscall(SYS_getdents64, dir, buf.data(), buf.size())) > 0;) {
            for (std::size_t at = 0; !down && at < static_cast<std::size_t>(n);) {
                const char* entry = buf.data() + at;
                const auto next = field<long long>(entry + kOffAt);
                at += field<unsigned short>(entry + kReclenAt);
                const char* name = entry + kNameAt;
                const std::string_view view(name);
                if (view == "." || view == ".." || ::unlinkat(dir, name, 0) == 0) {
                    continue;
                }
                const int sub = errno != EISDIR || depth == walk.size() || !same_mount(dir, name)
                                    ? -1
                                    : ::openat(dir, name, kDirFlags);
                if (sub < 0) {
                    ++left;
                    continue;
                }
                DirLevel& level = walk[depth++];
                level.fd = dir;
                level.resume = next;
                std::memcpy(level.name.data(), name, std::min(view.size() + 1, level.name.size()));
                dir = sub;
                from = 0;
                down = true;
            }
        }
        if (down) {
            continue;
        }
        if (depth == 0) {
            return left;
        }
        (void)::close(dir);
        const DirLevel& up = walk[--depth];
        dir = up.fd;
        from = up.resume;
        left += ::unlinkat(dir, up.name.data(), AT_REMOVEDIR) == 0 ? 0U : 1U;
    }
}

} // namespace

fs::path scratchpads_root(const EnvLookup& env) {
    const fs::path tmp = env("TMPDIR").value_or("/tmp");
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

bool same_mount(int dir, const char* name) noexcept {
    MountOf here;
    MountOf there;
    return mount_of(dir, "", kEmptyPath, here) && mount_of(dir, name, 0, there) && !there.root &&
           there.major == here.major && there.minor == here.minor;
}

std::size_t remove_dir(int at, const char* name, int dir, std::span<DirLevel> walk) noexcept {
    struct stat st{};
    if (::fstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
        return 1;
    }
    const std::size_t left = empty_dir(dir, walk);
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
                                     .fix = "make $TMPDIR/lol-<uid> a directory of yours"});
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
