#pragma once

// File-system primitives the file tools share: an owned fd, git's binary rule, the
// atomic durable write, and per-path mutation locks.

#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

inline constexpr std::size_t kBinarySniffBytes = 8UZ * 1024;
inline constexpr std::size_t kMaxEditableBytes = 5UZ * 1024 * 1024;
inline constexpr std::size_t kMaxReadBytes = 512UZ * 1024 * 1024; // read loads the whole file

// A file name stem made from an id the model or a server chose (a tool call id): kept as is when it
// is short and only [A-Za-z0-9_-], else "id-<hash>", so it can never name a path outside its dir.
[[nodiscard]] std::string safe_stem(std::string_view id);

// git's buffer_is_binary: a NUL in the first 8 KiB.
[[nodiscard]] bool looks_binary(std::string_view bytes) noexcept;

// The whole file, read with plain read(2) and never more than `max_bytes`: nullopt once the file
// holds more (it may grow after a size check, so the cap holds inside the read loop).
[[nodiscard]] std::expected<std::optional<std::string>, std::string>
read_file_upto(const std::filesystem::path& p, std::size_t max_bytes);
// read_file_upto with "over the cap" as an error that names the cap (by default read's own 512 MiB,
// so no read is unbounded).
[[nodiscard]] std::expected<std::string, std::string>
read_file(const std::filesystem::path& p, std::size_t max_bytes = kMaxReadBytes);

// `p` made absolute with every component resolved as the kernel does: symlinks through realpath
// before a later `..` applies. Components past the first one that does not exist are kept as given
// (a path about to be created); a `..` after such a component is an error, as it is for the kernel.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
resolve_dirs(const std::filesystem::path& p);

// Where a write to `p` lands, resolved as the kernel does: every directory component through
// realpath (symlinks before `..`), then a symlink chain on the last component followed to its final
// name, even when that does not exist yet (a dangling link is written through). The ownership and
// protected-path checks and the write itself all use this one answer.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
write_target(const std::filesystem::path& p);

// temp file in the same dir (O_EXCL|O_CLOEXEC) → mode of the old file → write → fsync → rename →
// fsync the directory. A symlink chain is written through to its final target (created when the
// link dangles); a file with more than one hard link is refused, unchanged.
[[nodiscard]] std::expected<void, std::string> write_atomic(const std::filesystem::path& p,
                                                            std::string_view content);

// The same for what lol itself saves (command output, pages, request bodies): always 0600.
[[nodiscard]] std::expected<void, std::string> write_private(const std::filesystem::path& p,
                                                             std::string_view content);

// Parallel edit/write calls to one file serialise and different files run in parallel. A lock
// holds the file's name (stable across a rename that replaces the inode) and, when it exists, its
// inode (shared by every hard link). Entries are dropped when the last holder lets go.
class PathLocks {
public:
    class Guard {
    public:
        Guard(PathLocks& owner, std::string key, std::shared_ptr<std::mutex> m);
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Guard(Guard&&) = delete;
        Guard& operator=(Guard&&) = delete;
        ~Guard();

    private:
        PathLocks& owner_;
        std::string key_;
        std::shared_ptr<std::mutex> mutex_;
        std::unique_lock<std::mutex> lock_;
    };

    // Every guard of one lock(path), released together.
    struct Held {
        std::vector<std::unique_ptr<Guard>> guards;
    };

    [[nodiscard]] Held lock(const std::filesystem::path& path);
    [[nodiscard]] std::size_t size() const;

private:
    friend class Guard;
    [[nodiscard]] std::unique_ptr<Guard> lock_one(std::string key);
    void release(const std::string& key);

    mutable std::mutex mutex_;
    std::map<std::string, std::weak_ptr<std::mutex>> locks_;
};

// realpath of the deepest existing ancestor + the rest: the identity of a path that may not exist.
[[nodiscard]] std::filesystem::path real_key(const std::filesystem::path& path);

// The lock identity of a path: its device and inode when it exists (hard links share one), else
// its real_key.
[[nodiscard]] std::string lock_key(const std::filesystem::path& path);

} // namespace lol::tools
