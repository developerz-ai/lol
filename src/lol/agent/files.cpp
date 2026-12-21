#include "lol/agent/files.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <climits>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <format>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <system_error>
#include <utility>

namespace lol::agent {

namespace {

// An open descriptor, closed on scope exit unless `close()` already reported the result.
class Fd {
public:
    explicit Fd(int fd) noexcept : fd_(fd) {}

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&&) = delete;
    Fd& operator=(Fd&&) = delete;

    ~Fd() {
        if (fd_ >= 0) {
            static_cast<void>(::close(fd_)); // error path only: the caller already failed
        }
    }

    [[nodiscard]] int get() const noexcept { return fd_; }

    [[nodiscard]] bool close() noexcept { return ::close(std::exchange(fd_, -1)) == 0; }

private:
    int fd_;
};

// The temp file of one write: removed on scope exit unless the rename consumed it.
class TempPath {
public:
    explicit TempPath(std::filesystem::path path) : path_(std::move(path)) {}

    TempPath(const TempPath&) = delete;
    TempPath& operator=(const TempPath&) = delete;
    TempPath(TempPath&&) = delete;
    TempPath& operator=(TempPath&&) = delete;

    ~TempPath() {
        if (!path_.empty()) {
            std::error_code ignored; // best effort: the write already reported its own error
            std::filesystem::remove(path_, ignored);
        }
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    void release() noexcept { path_.clear(); }

private:
    std::filesystem::path path_;
};

bool write_all(int fd, std::string_view data) {
    while (!data.empty()) {
        auto n = ::write(fd, data.data(), data.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

std::string os_error(std::string_view what, const std::filesystem::path& path) {
    return std::format("{} {}: {}",
                       what,
                       path.string(),
                       std::error_code(errno, std::generic_category()).message());
}

} // namespace

std::expected<std::string, std::string> read_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(os_error("cannot open", path));
    }
    std::ostringstream out;
    out << in.rdbuf(); // an empty file sets failbit on `out` only; `in` stays good
    if (in.bad()) {
        return std::unexpected(os_error("cannot read", path));
    }
    return std::move(out).str();
}

std::expected<FileHead, std::string> read_head(const std::filesystem::path& path,
                                               std::size_t limit) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(os_error("cannot open", path));
    }
    std::error_code ec;
    FileHead head;
    head.size = std::filesystem::file_size(path, ec);
    if (ec) {
        return std::unexpected(std::format("cannot stat {}: {}", path.string(), ec.message()));
    }
    head.text.resize(static_cast<std::size_t>(std::min<std::uintmax_t>(head.size, limit)));
    in.read(head.text.data(), static_cast<std::streamsize>(head.text.size()));
    if (in.bad()) {
        return std::unexpected(os_error("cannot read", path));
    }
    head.text.resize(static_cast<std::size_t>(in.gcount()));
    return head;
}

namespace {

// The real path of an open descriptor (Linux: /proc/self/fd; macOS: F_GETPATH).
std::expected<std::filesystem::path, std::string> path_of(int fd) {
#if defined(__APPLE__)
    std::array<char, PATH_MAX> buf{};
    if (::fcntl(fd, F_GETPATH, buf.data()) != 0) {
        return std::unexpected(std::error_code(errno, std::generic_category()).message());
    }
    return std::filesystem::path(buf.data());
#else
    std::error_code ec;
    auto p = std::filesystem::read_symlink(std::format("/proc/self/fd/{}", fd), ec);
    if (ec) {
        return std::unexpected(ec.message());
    }
    return p;
#endif
}

} // namespace

std::expected<FileHead, ContainedError> read_head_inside(const std::filesystem::path& root,
                                                         const std::filesystem::path& rel,
                                                         std::size_t limit) {
    using K = ContainedError::Kind;
    const auto path = root / rel;
    Fd fd{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK)};
    if (fd.get() < 0) {
        const auto kind = errno == ENOENT || errno == ENOTDIR ? K::missing : K::io;
        return std::unexpected(ContainedError{kind, os_error("cannot open", path)});
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) {
        return std::unexpected(ContainedError{K::io, os_error("cannot stat", path)});
    }
    if (!S_ISREG(st.st_mode)) {
        return std::unexpected(
            ContainedError{K::missing, std::format("{} is not a regular file", path.string())});
    }
    // The check reads the open descriptor: what is read below is what was checked.
    auto real = path_of(fd.get());
    std::error_code ec;
    auto base = std::filesystem::canonical(root, ec);
    if (!real || ec) {
        return std::unexpected(ContainedError{K::io,
                                              std::format("cannot resolve {}: {}",
                                                          path.string(),
                                                          real ? ec.message() : real.error())});
    }
    auto inside = real->lexically_relative(base);
    if (inside.empty() || *inside.begin() == "..") {
        return std::unexpected(ContainedError{
            K::outside, std::format("{} resolves outside {}", rel.string(), root.string())});
    }
    FileHead head;
    head.size = static_cast<std::uintmax_t>(st.st_size);
    head.text.resize(static_cast<std::size_t>(std::min<std::uintmax_t>(head.size, limit)));
    std::size_t got = 0;
    while (got < head.text.size()) {
        auto n = ::read(fd.get(), head.text.data() + got, head.text.size() - got);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return std::unexpected(ContainedError{K::io, os_error("cannot read", path)});
        }
        if (n == 0) {
            break;
        }
        got += static_cast<std::size_t>(n);
    }
    head.text.resize(got);
    return head;
}

std::expected<std::filesystem::path, std::string>
create_private_unique(const std::filesystem::path& root,
                      const std::filesystem::path& rel_dir,
                      std::string_view stem,
                      std::string_view text) {
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec) {
        return std::unexpected(std::format("cannot create {}: {}", root.string(), ec.message()));
    }
    auto dir = std::make_unique<Fd>(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (dir->get() < 0) {
        return std::unexpected(os_error("cannot open", root));
    }
    auto at = root;
    for (const auto& part : rel_dir) {
        const auto name = part.string();
        if (name.empty() || name == ".") {
            continue;
        }
        at /= part;
        if (name == "..") {
            return std::unexpected(std::format("{}: `..` is not allowed", at.string()));
        }
        if (::mkdirat(dir->get(), name.c_str(), 0700) != 0 && errno != EEXIST) {
            return std::unexpected(os_error("cannot create", at));
        }
        auto next = std::make_unique<Fd>(
            ::openat(dir->get(), name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (next->get() < 0) {
            if (errno == ELOOP || errno == ENOTDIR) {
                return std::unexpected(
                    std::format("{} is a symlink or not a directory; refusing to write through it",
                                at.string()));
            }
            return std::unexpected(os_error("cannot open", at));
        }
        dir = std::move(next);
    }
    for (unsigned n = 1; n < 100000; ++n) {
        const auto name = std::format("{}-{}.txt", stem, n);
        Fd fd{::openat(
            dir->get(), name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
        if (fd.get() < 0) {
            if (errno == EEXIST) {
                continue;
            }
            return std::unexpected(os_error("cannot create", at / name));
        }
        // 0600 whatever the umask: a spill can hold output read from a private file.
        if (::fchmod(fd.get(), 0600) != 0 || !write_all(fd.get(), text) || !fd.close()) {
            const auto err = os_error("cannot write", at / name);
            static_cast<void>(::unlinkat(dir->get(), name.c_str(), 0)); // already failing
            return std::unexpected(err);
        }
        return at / name;
    }
    return std::unexpected(std::format("no free name for {} in {}", stem, at.string()));
}

std::expected<void, std::string> write_text(const std::filesystem::path& path,
                                            std::string_view content) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        return std::unexpected(
            std::format("cannot create {}: {}", path.parent_path().string(), ec.message()));
    }
    // A replaced file keeps its mode, applied only after the write: until then the temp file is
    // 0600, so the new content is never readable more widely than the file it replaces. A new
    // file is created 0666 minus the umask, which is already its final mode.
    struct stat old{};
    const bool replacing = ::stat(path.c_str(), &old) == 0;
    const ::mode_t create_mode = replacing ? 0600 : 0666;
    // A random sibling name created with O_CREAT|O_EXCL|O_NOFOLLOW: nothing planted at it is
    // reused or followed.
    std::string name;
    int raw = -1;
    std::random_device rng;
    for (int attempt = 0; attempt < 16 && raw < 0; ++attempt) {
        const auto tag = (std::uint64_t{rng()} << 32U) | std::uint64_t{rng()};
        name = std::format("{}.tmp.{:016x}", path.string(), tag);
        raw =
            ::open(name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, create_mode);
        if (raw < 0 && errno != EEXIST) {
            break;
        }
    }
    Fd fd{raw};
    if (fd.get() < 0) {
        return std::unexpected(os_error("cannot create a temp file for", path));
    }
    TempPath tmp{name};
    if (!write_all(fd.get(), content)) {
        return std::unexpected(os_error("cannot write", tmp.path()));
    }
    if (replacing && ::fchmod(fd.get(), old.st_mode & 07777) != 0) {
        return std::unexpected(os_error("cannot set the mode of", tmp.path()));
    }
    if (!fd.close()) {
        return std::unexpected(os_error("cannot write", tmp.path()));
    }
    std::filesystem::rename(tmp.path(), path, ec);
    if (ec) {
        return std::unexpected(
            std::format("cannot rename onto {}: {}", path.string(), ec.message()));
    }
    tmp.release();
    return {};
}

std::uint64_t fnv1a(std::string_view data, std::uint64_t seed) {
    auto h = seed;
    for (auto c : data) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

std::uint64_t entry_fingerprint(const std::filesystem::path& path) {
    Fd fd{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK | O_NOFOLLOW)};
    if (fd.get() < 0) {
        const int err = errno;
        if (err == ENOENT) {
            return 0;
        }
        std::error_code ec;
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec))) {
            const auto target = std::filesystem::read_symlink(path, ec);
            return fnv1a("link:" + (ec ? std::string{} : target.string()));
        }
        return fnv1a(std::format("unreadable:{}", err));
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) {
        return fnv1a("unreadable");
    }
    if (!S_ISREG(st.st_mode)) {
        return fnv1a(std::format("type:{}", st.st_mode & S_IFMT));
    }
    std::array<char, std::size_t{64} * 1024> buf{};
    auto h = fnv1a("file:");
    for (;;) {
        const auto n = ::read(fd.get(), buf.data(), buf.size());
        if (n == 0) {
            return h;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return fnv1a("unreadable");
        }
        h = fnv1a(std::string_view(buf.data(), static_cast<std::size_t>(n)), h);
    }
}

std::string_view trim_chars(std::string_view s, std::string_view chars) {
    while (!s.empty() && chars.contains(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && chars.contains(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

std::string_view next_piece(std::string_view& rest, char sep) {
    const auto end = rest.find(sep);
    const auto piece = rest.substr(0, end);
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
    return piece;
}

} // namespace lol::agent
