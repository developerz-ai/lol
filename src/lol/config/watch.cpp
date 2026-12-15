#include "lol/config/watch.hpp"

#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <format>
#include <system_error>
#include <utility>

namespace lol::config {

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kDirEvents =
    IN_CLOSE_WRITE | IN_MODIFY | IN_MOVED_TO | IN_MOVED_FROM | IN_CREATE | IN_DELETE | IN_ATTRIB;

Error io_error(std::string what, int err) {
    return Error{.code = Code::io,
                 .message = std::format("{}: {}", what, std::generic_category().message(err)),
                 .fix = {}};
}

} // namespace

std::expected<FileWatcher, Error> FileWatcher::create(std::chrono::milliseconds debounce) {
    const int fd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) {
        return std::unexpected(io_error("cannot start a file watcher", errno));
    }
    return FileWatcher{fd, debounce};
}

FileWatcher::FileWatcher(FileWatcher&& other) noexcept
    : fd_{std::exchange(other.fd_, -1)}, debounce_{other.debounce_}, dirs_{std::move(other.dirs_)} {
}

FileWatcher& FileWatcher::operator=(FileWatcher&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = std::exchange(other.fd_, -1);
        debounce_ = other.debounce_;
        dirs_ = std::move(other.dirs_);
    }
    return *this;
}

FileWatcher::~FileWatcher() {
    if (fd_ >= 0) {
        ::close(fd_); // closing the inotify fd removes every watch
    }
}

std::expected<void, Error> FileWatcher::add(const fs::path& file) {
    const auto absolute = file.is_absolute() ? file : fs::absolute(file);
    const auto dir = absolute.parent_path();
    const int wd = ::inotify_add_watch(fd_, dir.c_str(), kDirEvents);
    if (wd < 0) {
        return std::unexpected(io_error(std::format("cannot watch {}", dir.string()), errno));
    }
    auto& entry = dirs_[wd]; // the kernel returns the same wd for the same directory
    entry.path = dir;
    entry.names.insert(absolute.filename().string());
    return {};
}

std::expected<bool, Error> FileWatcher::readable(std::chrono::milliseconds timeout) const {
    pollfd pfd{.fd = fd_, .events = POLLIN, .revents = 0};
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (true) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        const int n = ::poll(&pfd, 1, static_cast<int>(std::max<std::int64_t>(left.count(), 0)));
        if (n >= 0) {
            return n > 0;
        }
        if (errno != EINTR) {
            return std::unexpected(io_error("file watcher poll", errno));
        }
    }
}

std::expected<void, Error> FileWatcher::drain(std::set<fs::path>& changed) {
    alignas(inotify_event) std::array<char, std::size_t{16} * 1024> buffer{};
    while (true) {
        const auto n = ::read(fd_, buffer.data(), buffer.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN) { // == EWOULDBLOCK on Linux
                return {};
            }
            return std::unexpected(io_error("file watcher read", errno));
        }
        std::size_t at = 0;
        while (at + sizeof(inotify_event) <= static_cast<std::size_t>(n)) {
            inotify_event event{};
            std::copy_n(buffer.data() + at, sizeof(event), reinterpret_cast<char*>(&event));
            const std::string_view name_field{buffer.data() + at + sizeof(event), event.len};
            const std::string name{name_field.substr(0, name_field.find('\0'))};
            at += sizeof(event) + event.len;
            if ((event.mask & IN_Q_OVERFLOW) != 0) {
                // Events were lost: report every watched file, a reload is cheap.
                for (const auto& [wd, watched] : dirs_) {
                    for (const auto& file : watched.names) {
                        changed.insert(watched.path / file);
                    }
                }
                continue;
            }
            const auto dir = dirs_.find(event.wd);
            if (dir != dirs_.end() && dir->second.names.contains(name)) {
                changed.insert(dir->second.path / name);
            }
        }
    }
}

std::expected<std::vector<fs::path>, Error> FileWatcher::wait(std::chrono::milliseconds timeout) {
    std::set<fs::path> changed;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    // Until a watched file changes (events for other files in the dir don't count) or timeout.
    while (changed.empty()) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        auto ready = readable(std::max(left, std::chrono::milliseconds{0}));
        if (!ready) {
            return std::unexpected(std::move(ready.error()));
        }
        if (!*ready) {
            return std::vector<fs::path>{};
        }
        if (auto read = drain(changed); !read) {
            return std::unexpected(std::move(read.error()));
        }
    }
    // Debounce: keep collecting until the burst is quiet, but report a file that never stops
    // changing after 20 debounce periods.
    const auto settle_by = std::chrono::steady_clock::now() + 20 * debounce_;
    while (std::chrono::steady_clock::now() < settle_by) {
        auto ready = readable(debounce_);
        if (!ready) {
            return std::unexpected(std::move(ready.error()));
        }
        if (!*ready) {
            break;
        }
        if (auto read = drain(changed); !read) {
            return std::unexpected(std::move(read.error()));
        }
    }
    return std::vector<fs::path>{changed.begin(), changed.end()};
}

} // namespace lol::config
