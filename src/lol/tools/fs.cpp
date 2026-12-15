#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <random>
#include <system_error>
#include <utility>

namespace lol::tools {

namespace {

std::string sys_error(const std::filesystem::path& p, std::string_view what) {
    return std::format(
        "{}: {} failed: {}", p.string(), what, std::generic_category().message(errno));
}

std::expected<void, std::string>
write_all(int fd, std::string_view content, const std::filesystem::path& p) {
    while (!content.empty()) {
        const auto n = ::write(fd, content.data(), content.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(sys_error(p, "write"));
        }
        content.remove_prefix(static_cast<std::size_t>(n));
    }
    return {};
}

std::expected<void, std::string>
pwrite_all(int fd, std::string_view content, const std::filesystem::path& p) {
    off_t at = 0;
    while (!content.empty()) {
        const auto n = ::pwrite(fd, content.data(), content.size(), at);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(sys_error(p, "write"));
        }
        content.remove_prefix(static_cast<std::size_t>(n));
        at += n;
    }
    return {};
}

// A file from an open fd with bounded read(2) calls, stopping once it holds more than `max_bytes`
// (nullopt): the limit holds for a file that grows after its size was checked. A file truncated
// while it is read ends the copy early instead of faulting (an mmap of it would SIGBUS).
std::expected<std::optional<std::string>, std::string>
read_fd(int fd, const std::filesystem::path& p, std::size_t max_bytes) {
    std::string out;
    std::array<char, 64UZ * 1024> buf{};
    for (;;) {
        const auto n = ::read(fd, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(sys_error(p, "read"));
        }
        if (n == 0) {
            return out;
        }
        if (static_cast<std::size_t>(n) > max_bytes - out.size()) {
            return std::nullopt;
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
}

// Rewrites a hard-linked inode in place (renaming would detach this name from the other links)
// without ever losing the old bytes: the space is reserved before the first byte changes, and a
// failed write puts the original back.
std::expected<void, std::string> rewrite_in_place(const std::filesystem::path& target,
                                                  std::string_view content) {
    const UniqueFd fd(::open(target.c_str(), O_RDWR | O_CLOEXEC));
    if (!fd) {
        return std::unexpected(sys_error(target, "open"));
    }
    auto read = read_fd(fd.get(), target, kMaxReadBytes);
    if (!read) {
        return std::unexpected(read.error());
    }
    const std::optional<std::string>& within_cap = *read;
    if (!within_cap) {
        return std::unexpected(std::format(
            "{} is over {} bytes; the file is unchanged", target.string(), kMaxReadBytes));
    }
    const auto& original = *within_cap;
    if (!content.empty()) {
        if (const int rc = ::posix_fallocate(fd.get(), 0, static_cast<off_t>(content.size()));
            rc != 0) {
            return std::unexpected(std::format("{}: reserving {} bytes failed: {}; the file is "
                                               "unchanged",
                                               target.string(),
                                               content.size(),
                                               std::generic_category().message(rc)));
        }
    }
    auto written = pwrite_all(fd.get(), content, target);
    if (written && ::ftruncate(fd.get(), static_cast<off_t>(content.size())) != 0) {
        written = std::unexpected(sys_error(target, "truncate"));
    }
    if (!written) {
        const bool restored = pwrite_all(fd.get(), original, target) &&
                              ::ftruncate(fd.get(), static_cast<off_t>(original.size())) == 0 &&
                              ::fsync(fd.get()) == 0;
        return std::unexpected(std::format("{}; {}",
                                           written.error(),
                                           restored ? "the original content was put back"
                                                    : "restoring the original content also "
                                                      "failed: the file may be damaged"));
    }
    if (::fsync(fd.get()) != 0) {
        return std::unexpected(sys_error(target, "fsync"));
    }
    return {};
}

// Makes a rename durable: the new directory entry survives a crash only once the directory
// itself is synced.
std::expected<void, std::string> sync_dir(const std::filesystem::path& dir) {
    const UniqueFd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!fd) {
        return std::unexpected(sys_error(dir, "open"));
    }
    if (::fsync(fd.get()) != 0) {
        return std::unexpected(sys_error(dir, "fsync"));
    }
    return {};
}

std::string temp_name(const std::filesystem::path& target) {
    static constexpr std::string_view kHex = "0123456789abcdef";
    thread_local std::mt19937_64 rng{std::random_device{}()};
    std::string suffix(8, '0');
    auto bits = rng();
    for (auto& c : suffix) {
        c = kHex[bits & 0xfU];
        bits >>= 4U;
    }
    return std::format(".{}.lol-{}", target.filename().string(), suffix);
}

} // namespace

UniqueFd& UniqueFd::operator=(UniqueFd&& other) noexcept {
    if (this != &other) {
        reset();
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

UniqueFd::~UniqueFd() {
    reset();
}

void UniqueFd::reset() noexcept {
    if (fd_ >= 0) {
        (void)::close(fd_); // close errors on a read-only fd carry no data loss
        fd_ = -1;
    }
}

std::string safe_stem(std::string_view id) {
    constexpr std::size_t kMaxStem = 64;
    const bool plain = !id.empty() && id.size() <= kMaxStem && std::ranges::all_of(id, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
    });
    if (plain) {
        return std::string(id);
    }
    // FNV-1a: stable across runs, so the same id always names the same file
    std::uint64_t h = 14695981039346656037ULL;
    for (const char c : id) {
        h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    }
    return std::format("id-{:016x}", h);
}

bool looks_binary(std::string_view bytes) noexcept {
    return bytes.substr(0, kBinarySniffBytes).find('\0') != std::string_view::npos;
}

std::expected<std::optional<std::string>, std::string>
read_file_upto(const std::filesystem::path& p, std::size_t max_bytes) {
    const UniqueFd fd(::open(p.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd) {
        return std::unexpected(sys_error(p, "open"));
    }
    return read_fd(fd.get(), p, max_bytes);
}

std::expected<std::string, std::string> read_file(const std::filesystem::path& p,
                                                  std::size_t max_bytes) {
    auto r = read_file_upto(p, max_bytes);
    if (!r) {
        return std::unexpected(r.error());
    }
    std::optional<std::string>& within_cap = *r;
    if (!within_cap) {
        return std::unexpected(
            std::format("{} is over {} bytes (it grew while being read)", p.string(), max_bytes));
    }
    return std::move(*within_cap);
}

std::expected<std::filesystem::path, std::string> write_target(const std::filesystem::path& p) {
    constexpr int kMaxHops = 40; // the kernel's own ELOOP limit
    std::error_code ec;
    std::filesystem::path at = std::filesystem::absolute(p, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", p.string(), ec.message()));
    }
    for (int hop = 0; hop < kMaxHops; ++hop) {
        const auto name = at.filename();
        if (name.empty() || name == "." || name == "..") {
            return std::filesystem::weakly_canonical(at, ec); // a directory, not a file to write
        }
        // The directory part through realpath: symlinks resolve before `..` is applied, in the
        // kernel's order, so `alias/../file` with alias → real/sub names real/file.
        auto dir = std::filesystem::weakly_canonical(at.parent_path(), ec);
        if (ec) {
            return std::unexpected(std::format("{}: {}", p.string(), ec.message()));
        }
        auto candidate = dir / name;
        if (!std::filesystem::is_symlink(candidate, ec)) {
            return candidate;
        }
        auto next = std::filesystem::read_symlink(candidate, ec);
        if (ec) {
            return std::unexpected(
                std::format("{}: cannot resolve symlink: {}", p.string(), ec.message()));
        }
        at = next.is_absolute() ? next : dir / next;
    }
    return std::unexpected(std::format("{}: too many levels of symbolic links", p.string()));
}

std::expected<void, std::string> write_atomic(const std::filesystem::path& p,
                                              std::string_view content) {
    const auto followed = write_target(p);
    if (!followed) {
        return std::unexpected(followed.error());
    }
    const auto& target = *followed;
    struct stat st{};
    const bool exists = ::stat(target.c_str(), &st) == 0;
    if (!exists && errno != ENOENT) {
        return std::unexpected(sys_error(target, "stat"));
    }
    if (exists && st.st_nlink > 1) {
        return rewrite_in_place(target, content);
    }
    const auto tmp = target.parent_path() / temp_name(target);
    const mode_t mode = exists ? (st.st_mode & 07777) : 0666;
    UniqueFd fd(::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode));
    if (!fd) {
        return std::unexpected(sys_error(tmp, "create"));
    }

    struct TempGuard {
        const std::filesystem::path& path;
        bool armed = true;

        explicit TempGuard(const std::filesystem::path& p) : path(p) {}

        TempGuard(const TempGuard&) = delete;
        TempGuard& operator=(const TempGuard&) = delete;
        TempGuard(TempGuard&&) = delete;
        TempGuard& operator=(TempGuard&&) = delete;

        ~TempGuard() {
            if (armed) {
                (void)::unlink(path.c_str()); // the write already failed; this only tidies
            }
        }
    } guard(tmp);

    if (exists && ::fchmod(fd.get(), mode) != 0) {
        return std::unexpected(sys_error(tmp, "chmod"));
    }
    if (auto w = write_all(fd.get(), content, tmp); !w) {
        return w;
    }
    if (::fsync(fd.get()) != 0) {
        return std::unexpected(sys_error(tmp, "fsync"));
    }
    if (::close(fd.release()) != 0) {
        return std::unexpected(sys_error(tmp, "close"));
    }
    if (::rename(tmp.c_str(), target.c_str()) != 0) {
        return std::unexpected(sys_error(target, "rename"));
    }
    guard.armed = false;
    if (auto synced = sync_dir(target.parent_path()); !synced) {
        return std::unexpected(std::format(
            "{} was written, but making it durable failed: {}", target.string(), synced.error()));
    }
    return {};
}

std::filesystem::path real_key(const std::filesystem::path& path) {
    std::error_code ec;
    auto abs = std::filesystem::absolute(path, ec).lexically_normal();
    return std::filesystem::weakly_canonical(abs, ec).lexically_normal();
}

std::string lock_key(const std::filesystem::path& path) {
    // An existing file is its inode: two hard links to it are one lock.
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0) {
        return std::format("inode {}:{}", st.st_dev, st.st_ino);
    }
    return "path " + real_key(path).string();
}

PathLocks::Guard::Guard(PathLocks& owner, std::string key, std::shared_ptr<std::mutex> m)
    : owner_(owner), key_(std::move(key)), mutex_(std::move(m)), lock_(*mutex_) {
}

PathLocks::Guard::~Guard() {
    lock_.unlock();
    mutex_.reset();
    owner_.release(key_);
}

std::unique_ptr<PathLocks::Guard> PathLocks::lock_one(std::string key) {
    std::shared_ptr<std::mutex> m;
    {
        const std::scoped_lock lock(mutex_);
        auto& slot = locks_[key];
        m = slot.lock();
        if (!m) {
            m = std::make_shared<std::mutex>();
            slot = m;
        }
    }
    return std::make_unique<Guard>(*this, std::move(key), std::move(m));
}

PathLocks::Held PathLocks::lock(const std::filesystem::path& path) {
    // The name stays one lock across a rename that replaces its inode; the inode joins every hard
    // link of it. Taken in key order, so two holders of overlapping sets never deadlock.
    const auto named = write_target(path);
    std::vector<std::string> keys{"path " + (named ? *named : real_key(path)).string()};
    if (auto inode = lock_key(path); inode.starts_with("inode ")) {
        keys.push_back(std::move(inode));
    }
    std::ranges::sort(keys);
    Held held;
    for (auto& k : keys) {
        held.guards.push_back(lock_one(std::move(k)));
    }
    return held;
}

void PathLocks::release(const std::string& key) {
    const std::scoped_lock lock(mutex_);
    if (const auto it = locks_.find(key); it != locks_.end() && it->second.expired()) {
        locks_.erase(it);
    }
}

std::size_t PathLocks::size() const {
    const std::scoped_lock lock(mutex_);
    return locks_.size();
}

} // namespace lol::tools
