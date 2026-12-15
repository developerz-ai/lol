#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <format>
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

std::expected<MappedFile, std::string> MappedFile::open(const std::filesystem::path& p) {
    const UniqueFd fd(::open(p.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd) {
        return std::unexpected(sys_error(p, "open"));
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) {
        return std::unexpected(sys_error(p, "stat"));
    }
    MappedFile m;
    m.size_ = static_cast<std::size_t>(st.st_size);
    if (m.size_ == 0) {
        return m;
    }
    void* data = ::mmap(nullptr, m.size_, PROT_READ, MAP_PRIVATE, fd.get(), 0);
    if (data == MAP_FAILED) {
        return std::unexpected(sys_error(p, "mmap"));
    }
    m.data_ = data;
    (void)::madvise(m.data_, m.size_, MADV_SEQUENTIAL); // a hint; failure changes nothing
    return m;
}

MappedFile::MappedFile(MappedFile&& other) noexcept
    : data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)) {
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
    if (this != &other) {
        if (data_ != nullptr) {
            (void)::munmap(data_, size_);
        }
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

MappedFile::~MappedFile() {
    if (data_ != nullptr) {
        (void)::munmap(data_, size_); // only fails for an invalid range, which we never pass
    }
}

std::string_view MappedFile::view() const noexcept {
    return data_ == nullptr ? std::string_view{}
                            : std::string_view(static_cast<const char*>(data_), size_);
}

bool looks_binary(std::string_view bytes) noexcept {
    return bytes.substr(0, kBinarySniffBytes).find('\0') != std::string_view::npos;
}

std::expected<std::string, std::string> read_file(const std::filesystem::path& p) {
    auto m = MappedFile::open(p);
    if (!m) {
        return std::unexpected(m.error());
    }
    return std::string(m->view());
}

std::expected<void, std::string> write_atomic(const std::filesystem::path& p,
                                              std::string_view content) {
    std::filesystem::path target = p;
    std::error_code ec;
    if (std::filesystem::is_symlink(p, ec)) {
        target = std::filesystem::weakly_canonical(p, ec);
        if (ec) {
            return std::unexpected(
                std::format("{}: cannot resolve symlink: {}", p.string(), ec.message()));
        }
    }
    struct stat st{};
    const bool exists = ::stat(target.c_str(), &st) == 0;
    if (!exists && errno != ENOENT) {
        return std::unexpected(sys_error(target, "stat"));
    }
    if (exists && st.st_nlink > 1) {
        // Renaming would detach this name from the other links; rewrite the shared inode instead.
        const UniqueFd fd(::open(target.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC));
        if (!fd) {
            return std::unexpected(sys_error(target, "open"));
        }
        if (auto w = write_all(fd.get(), content, target); !w) {
            return w;
        }
        if (::fsync(fd.get()) != 0) {
            return std::unexpected(sys_error(target, "fsync"));
        }
        return {};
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
    return {};
}

std::filesystem::path real_key(const std::filesystem::path& path) {
    std::error_code ec;
    auto abs = std::filesystem::absolute(path, ec).lexically_normal();
    return std::filesystem::weakly_canonical(abs, ec).lexically_normal();
}

PathLocks::Guard::Guard(PathLocks& owner, std::filesystem::path key, std::shared_ptr<std::mutex> m)
    : owner_(owner), key_(std::move(key)), mutex_(std::move(m)), lock_(*mutex_) {
}

PathLocks::Guard::~Guard() {
    lock_.unlock();
    mutex_.reset();
    owner_.release(key_);
}

std::unique_ptr<PathLocks::Guard> PathLocks::lock(const std::filesystem::path& path) {
    auto key = real_key(path);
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

void PathLocks::release(const std::filesystem::path& key) {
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
