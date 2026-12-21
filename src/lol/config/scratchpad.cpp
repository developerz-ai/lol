#include "lol/config/scratchpad.hpp"

#include "lol/config/fd.hpp"
#include "lol/config/private_dir.hpp"
#include "lol/config/project.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <format>
#include <string_view>
#include <system_error>

namespace lol::config {

namespace fs = std::filesystem;

namespace {

std::string errno_text(const fs::path& path) {
    return std::format("{}: {}", path.string(), std::generic_category().message(errno));
}

// `name` under `at` as a directory of ours, closed to others: made 0700 when missing, its mode
// set to 0700 when it is not (the umask, or a mode another program left). Never through a
// symlink: one there, another user's directory or anything else is the reason it is refused.
std::expected<Fd, std::string> private_at(int at, const fs::path& name) {
    if (::mkdirat(at, name.c_str(), 0700) != 0 && errno != EEXIST) {
        return std::unexpected(errno_text(name));
    }
    Fd fd{::openat(at, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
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
    if ((st.st_mode & 07777) != 0700 && ::fchmod(fd.get(), 0700) != 0) {
        return std::unexpected(errno_text(name));
    }
    return fd;
}

// What a session left there (a crash, or the same session resumed): a scratchpad starts empty.
// Only below directories already proven ours, so nobody else can swap a symlink in.
std::expected<void, std::string> clear(const fs::path& dir) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", dir.string(), ec.message()));
    }
    return {};
}

} // namespace

fs::path scratchpads_root(const EnvLookup& env) {
    const fs::path tmp = env("TMPDIR").value_or("/tmp");
    return tmp / std::format("lol-{}", ::geteuid()) / "scratchpad";
}

std::string scratchpad_name(std::int64_t session, const fs::path& lol_dir) {
    return std::format("{}-{}", session, path_hash(lol_dir));
}

bool own_private_dir(const fs::path& dir) {
    struct stat st{};
    return ::lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() &&
           (st.st_mode & 077) == 0;
}

std::expected<Scratchpad, Error>
Scratchpad::open(const fs::path& root, const fs::path& fallback, const std::string& name) {
    const auto made = [&]() -> std::expected<fs::path, std::string> {
        auto base = private_at(AT_FDCWD, root.parent_path());
        if (!base) {
            return std::unexpected(std::move(base.error()));
        }
        auto pads = private_at(base->get(), root.filename());
        if (!pads) {
            return std::unexpected(std::move(pads.error()));
        }
        if (auto cleared = clear(root / name); !cleared) {
            return std::unexpected(std::move(cleared.error()));
        }
        if (auto own = private_at(pads->get(), name); !own) {
            return std::unexpected(std::move(own.error()));
        }
        return root / name;
    }();
    if (made) {
        return Scratchpad(*made, {});
    }
    const auto dir = fallback / "scratchpad" / name;
    const auto fail = [&](std::string why) {
        return std::unexpected(
            Error{.code = Code::io,
                  .message = std::format("{}; {}", made.error(), why),
                  .fix = "check the permissions of $TMPDIR and the scratch dir"});
    };
    if (auto cleared = clear(dir); !cleared) {
        return fail(cleared.error());
    }
    if (const auto ec = create_private_dir(dir)) {
        return fail(std::format("{}: {}", dir.string(), ec.message()));
    }
    return Scratchpad(dir, made.error());
}

Scratchpad::Scratchpad(Scratchpad&& other) noexcept
    : path_(std::exchange(other.path_, {})), refused_(std::move(other.refused_)) {
}

Scratchpad::~Scratchpad() {
    if (path_.empty()) {
        return;
    }
    // The directory itself, and only when it is ours: a symlink put in its place is left alone.
    // remove_all unlinks a symlink inside, never what it names.
    struct stat st{};
    if (::lstat(path_.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid()) {
        std::error_code ignored; // a destructor cannot report: the daily maintenance sweeps it
        fs::remove_all(path_, ignored);
    }
}

} // namespace lol::config
