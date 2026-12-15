#include "lol/agent/files.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <format>
#include <fstream>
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

std::expected<void, std::string> write_text(const std::filesystem::path& path,
                                            std::string_view content) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        return std::unexpected(
            std::format("cannot create {}: {}", path.parent_path().string(), ec.message()));
    }
    // A random sibling name created with O_CREAT|O_EXCL|O_NOFOLLOW: nothing planted at it is
    // reused or followed. Mode 0666 lets the umask decide a new file's permissions.
    std::string name;
    int raw = -1;
    std::random_device rng;
    for (int attempt = 0; attempt < 16 && raw < 0; ++attempt) {
        const auto tag = (std::uint64_t{rng()} << 32U) | std::uint64_t{rng()};
        name = std::format("{}.tmp.{:016x}", path.string(), tag);
        raw = ::open(name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0666);
        if (raw < 0 && errno != EEXIST) {
            break;
        }
    }
    Fd fd{raw};
    if (fd.get() < 0) {
        return std::unexpected(os_error("cannot create a temp file for", path));
    }
    TempPath tmp{name};
    // A replaced file keeps its mode; a new one keeps what the umask gave it.
    if (struct stat old{};
        ::stat(path.c_str(), &old) == 0 && ::fchmod(fd.get(), old.st_mode & 07777) != 0) {
        return std::unexpected(os_error("cannot set the mode of", tmp.path()));
    }
    if (!write_all(fd.get(), content)) {
        return std::unexpected(os_error("cannot write", tmp.path()));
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

} // namespace lol::agent
