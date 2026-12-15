#pragma once

// File-system primitives the file tools share: an owned fd, an mmap view, git's binary rule, the
// atomic durable write, and per-path mutation locks.

#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace lol::tools {

class UniqueFd {
public:
    UniqueFd() = default;

    explicit UniqueFd(int fd) noexcept : fd_(fd) {}

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

    UniqueFd& operator=(UniqueFd&& other) noexcept;
    ~UniqueFd();

    [[nodiscard]] int get() const noexcept { return fd_; }

    [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }

    [[nodiscard]] int release() noexcept { return std::exchange(fd_, -1); }

    void reset() noexcept;

private:
    int fd_ = -1;
};

// A read-only MAP_PRIVATE view of a whole file, unmapped in the destructor.
class MappedFile {
public:
    [[nodiscard]] static std::expected<MappedFile, std::string>
    open(const std::filesystem::path& p);

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;
    ~MappedFile();

    [[nodiscard]] std::string_view view() const noexcept;

private:
    MappedFile() = default;
    void* data_ = nullptr;
    std::size_t size_ = 0;
};

inline constexpr std::size_t kBinarySniffBytes = 8UZ * 1024;
inline constexpr std::size_t kMaxEditableBytes = 5UZ * 1024 * 1024;

// git's buffer_is_binary: a NUL in the first 8 KiB.
[[nodiscard]] bool looks_binary(std::string_view bytes) noexcept;

// Whole file into a string (callers cap the size first).
[[nodiscard]] std::expected<std::string, std::string> read_file(const std::filesystem::path& p);

// temp file in the same dir (O_EXCL|O_CLOEXEC) → mode of the old file → write → fsync → rename.
// A symlink is written through to its target; a file with hard links is rewritten in place.
[[nodiscard]] std::expected<void, std::string> write_atomic(const std::filesystem::path& p,
                                                            std::string_view content);

// One mutex per real path, so parallel edit/write calls to one file serialise and different files
// run in parallel. Entries are dropped when the last holder lets go.
class PathLocks {
public:
    class Guard {
    public:
        Guard(PathLocks& owner, std::filesystem::path key, std::shared_ptr<std::mutex> m);
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Guard(Guard&&) = delete;
        Guard& operator=(Guard&&) = delete;
        ~Guard();

    private:
        PathLocks& owner_;
        std::filesystem::path key_;
        std::shared_ptr<std::mutex> mutex_;
        std::unique_lock<std::mutex> lock_;
    };

    [[nodiscard]] std::unique_ptr<Guard> lock(const std::filesystem::path& path);
    [[nodiscard]] std::size_t size() const;

private:
    friend class Guard;
    void release(const std::filesystem::path& key);

    mutable std::mutex mutex_;
    std::map<std::filesystem::path, std::weak_ptr<std::mutex>> locks_;
};

// realpath of the deepest existing ancestor + the rest: the identity of a path that may not exist.
[[nodiscard]] std::filesystem::path real_key(const std::filesystem::path& path);

} // namespace lol::tools
