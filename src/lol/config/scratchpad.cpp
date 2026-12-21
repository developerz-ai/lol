#include "lol/config/scratchpad.hpp"

#include "lol/config/project.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <format>
#include <random>
#include <string_view>
#include <system_error>

namespace lol::config {

namespace fs = std::filesystem;

namespace {

// How deep a scratchpad is emptied: a frame of 2 KiB each, in the guard's child too. What is
// deeper stays, with the directories above it.
constexpr int kDepth = 16;

constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

std::string errno_text(const fs::path& path) {
    return std::format("{}: {}", path.string(), std::generic_category().message(errno));
}

// Makes `name` in `at` 0700 whatever the umask: mkdirat takes the umask's bits off, fchmodat
// puts them back. Relative to `at`, a directory already proven ours, or (lol-<uid>) in a sticky
// /tmp where nobody else can rename our entry. errno is mkdirat's (EEXIST: it was there).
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

// Both levels of the root, made when missing.
std::expected<Fd, std::string> pads_dir(const fs::path& root) {
    const auto base_name = root.parent_path();
    if (!make_private_at(AT_FDCWD, base_name.c_str()) && errno != EEXIST) {
        return std::unexpected(errno_text(base_name));
    }
    auto base = own_dir_at(AT_FDCWD, base_name, true);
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

// Empties the directory `dir` is open on, never through a symlink: each entry is unlinked, a
// directory emptied first and then removed. What cannot go (deeper, busy) stays.
void empty_dir(int dir, int depth) noexcept {
    alignas(8) std::array<char, 2048> buf{};
    // The kernel's `linux_dirent64` (u64 ino, s64 off, u16 reclen, u8 type, name): a fixed ABI.
    // Not `struct dirent64`, which musl does not declare; not readdir, which allocates.
    constexpr std::size_t kReclenAt = 16;
    constexpr std::size_t kNameAt = 19;
    for (;;) {
        const long n = ::syscall(SYS_getdents64, dir, buf.data(), buf.size());
        if (n <= 0) {
            return;
        }
        for (std::size_t at = 0; at < static_cast<std::size_t>(n);) {
            unsigned short reclen = 0;
            std::memcpy(&reclen, &buf[at + kReclenAt], sizeof reclen);
            const char* name = &buf[at + kNameAt];
            at += reclen;
            const std::string_view entry(name);
            if (entry == "." || entry == ".." || ::unlinkat(dir, name, 0) == 0 || errno != EISDIR ||
                depth == 0) {
                continue;
            }
            const int sub = ::openat(dir, name, kDirFlags);
            if (sub < 0) {
                continue;
            }
            empty_dir(sub, depth - 1);
            (void)::close(sub);
            (void)::unlinkat(dir, name, AT_REMOVEDIR);
        }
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

void remove_dir(int at, const char* name, int dir) noexcept {
    struct stat st{};
    if (::fstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
        return;
    }
    empty_dir(dir, kDepth);
    struct stat named{};
    if (::fstatat(at, name, &named, AT_SYMLINK_NOFOLLOW) == 0 && named.st_dev == st.st_dev &&
        named.st_ino == st.st_ino) {
        (void)::unlinkat(at, name, AT_REMOVEDIR);
    }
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
        remove_dir(root_.get(), path_.filename().c_str(), dir_.get());
    }
}

} // namespace lol::config
