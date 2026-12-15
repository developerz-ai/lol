#include "lol/config/watch.hpp"

#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <format>
#include <optional>
#include <system_error>
#include <utility>

namespace lol::config {

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kDirEvents = IN_CLOSE_WRITE | IN_MODIFY | IN_MOVED_TO | IN_MOVED_FROM |
                                     IN_CREATE | IN_DELETE | IN_ATTRIB | IN_DELETE_SELF |
                                     IN_MOVE_SELF;

// Reads per drain(): a directory under a write storm cannot keep wait() past its deadlines.
constexpr int kMaxReadsPerDrain = 16;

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
    : fd_{std::exchange(other.fd_, -1)}
    , debounce_{other.debounce_}
    , files_{std::move(other.files_)}
    , dirs_{std::move(other.dirs_)}
    , ancestors_{std::move(other.ancestors_)}
    , bound_{std::move(other.bound_)}
    , incomplete_{other.incomplete_} {
}

FileWatcher& FileWatcher::operator=(FileWatcher&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = std::exchange(other.fd_, -1);
        debounce_ = other.debounce_;
        files_ = std::move(other.files_);
        dirs_ = std::move(other.dirs_);
        ancestors_ = std::move(other.ancestors_);
        bound_ = std::move(other.bound_);
        incomplete_ = other.incomplete_;
    }
    return *this;
}

FileWatcher::~FileWatcher() {
    if (fd_ >= 0) {
        ::close(fd_); // closing the inotify fd removes every watch
    }
}

namespace {

// Symlinks followed before giving up, as the kernel does (SYMLOOP_MAX).
constexpr int kMaxLinkDepth = 40;

// Follows a path the way the kernel does, one component at a time, and records every directory it
// enters and every symlink it crosses, in a directory component (`current/config.toml` with
// `current` a link) or as the final entry, as a real directory plus a name, so each one can be
// watched. A directory component that
// does not exist blocks the walk as it blocks the kernel (`missing/../config.toml` cannot be
// opened): the walk ends there, at the name whose creation changes the answer. Gives up after
// kMaxLinkDepth links: a loop.
class Resolver {
public:
    // Every symlink crossed so far, in order.
    [[nodiscard]] const std::vector<fs::path>& crossed() const { return crossed_; }

    // Every directory entered so far, also one left again with `..`.
    [[nodiscard]] const std::vector<fs::path>& traversed() const { return traversed_; }

    // The real path of `path`, following the final entry too; nullopt on a loop or unreadable
    // link. Components that do not exist yet are kept as they are.
    std::optional<fs::path> full(const fs::path& path) {
        auto at = entry(path);
        std::error_code ec;
        while (at && !blocked_ && fs::is_symlink(*at, ec)) {
            at = follow(*at);
        }
        return at;
    }

private:
    // The real directory of `path` plus its last name: links are followed in directory
    // components only.
    std::optional<fs::path> entry(const fs::path& path) {
        auto real = path.root_path();
        std::vector<fs::path> parts;
        for (const auto& part : path.relative_path()) {
            if (!part.empty() && part != ".") {
                parts.push_back(part);
            }
        }
        std::error_code ec;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (parts[i] == "..") {
                real = real.parent_path();
                continue;
            }
            auto next = real / parts[i];
            if (i + 1 < parts.size() && fs::is_symlink(next, ec)) {
                auto followed = follow(next);
                if (!followed || blocked_) {
                    return followed;
                }
                if (!fs::is_directory(*followed, ec)) {
                    blocked_ = true; // a link to a missing directory blocks the walk too
                    return followed;
                }
                next = std::move(*followed);
            } else if (i + 1 < parts.size() && !fs::is_directory(next, ec)) {
                blocked_ = true; // the walk cannot pass a missing directory
                return next;
            }
            if (i + 1 < parts.size()) {
                traversed_.push_back(next);
            }
            real = std::move(next);
        }
        return real;
    }

    // Records the symlink `link` (a real directory plus a name) and resolves its target.
    std::optional<fs::path> follow(const fs::path& link) {
        if (--budget_ < 0) {
            return std::nullopt;
        }
        crossed_.push_back(link);
        std::error_code ec;
        auto target = fs::read_symlink(link, ec);
        if (ec) {
            return std::nullopt;
        }
        return full(target.is_relative() ? link.parent_path() / target : target);
    }

    std::vector<fs::path> crossed_;
    std::vector<fs::path> traversed_;
    int budget_ = kMaxLinkDepth;
    bool blocked_ = false;
};

// Everything `file` depends on, itself first: the directories its path enters (also one left again
// with `..`), each symlink crossed, and the final path, which may not exist yet, or the first
// missing directory that blocks the walk. Each is a name in a directory that can be watched.
std::vector<fs::path> dependencies(const fs::path& file) {
    Resolver resolver;
    const auto end = resolver.full(file);
    std::vector<fs::path> deps{file};
    const auto add = [&](const fs::path& dep) {
        if (dep.has_relative_path() && std::ranges::find(deps, dep) == deps.end()) {
            deps.push_back(dep);
        }
    };
    std::ranges::for_each(resolver.traversed(), add);
    std::ranges::for_each(resolver.crossed(), add);
    if (end) {
        add(*end);
    }
    return deps;
}

} // namespace

std::expected<void, Error> FileWatcher::add(const fs::path& file) {
    const auto absolute = file.is_absolute() ? file : fs::absolute(file);
    const auto dir = absolute.parent_path();
    // The directory must exist: probe it for the error; reconcile() adds the same watch again.
    const int wd = ::inotify_add_watch(fd_, dir.c_str(), kDirEvents);
    if (wd < 0) {
        return std::unexpected(io_error(std::format("cannot watch {}", dir.string()), errno));
    }
    if (!dirs_.contains(wd)) {
        dirs_[wd]; // owned from here, so reconcile() removes it if nothing needs it
    }
    files_.insert(absolute);
    Changed ignored; // a new file has nothing to report yet
    reconcile(ignored);
    return {};
}

int FileWatcher::watch_ancestor(const fs::path& dir) {
    std::error_code ec;
    auto at = dir.parent_path();
    while (!at.empty() && !fs::is_directory(at, ec) && at.has_parent_path() &&
           at.parent_path() != at) {
        at = at.parent_path();
    }
    // IN_MASK_ADD: the ancestor may be a watched directory too; keep its events.
    return ::inotify_add_watch(fd_, at.c_str(), IN_CREATE | IN_MOVED_TO | IN_ONLYDIR | IN_MASK_ADD);
}

void FileWatcher::reconcile(Changed& changed) {
    std::map<int, Dir> next;
    std::set<int> wake;
    std::map<fs::path, std::vector<Binding>> bound;
    bool incomplete = false;
    for (const auto& file : files_) {
        auto& bindings = bound[file];
        for (const auto& dep : dependencies(file)) {
            const auto dir = dep.parent_path();
            auto name = dep.filename().string();
            // The kernel returns the descriptor it already has for the same directory (inode).
            const int wd = ::inotify_add_watch(fd_, dir.c_str(), kDirEvents);
            if (wd < 0) {
                incomplete = true; // not there yet: wake when it, or a parent on the way, appears
                if (const int ancestor = watch_ancestor(dir); ancestor >= 0) {
                    wake.insert(ancestor);
                }
                bindings.emplace_back(-1, dep.string());
                continue;
            }
            next[wd].names[name].insert(file);
            bindings.emplace_back(wd, std::move(name));
        }
        if (const auto old = bound_.find(file); old != bound_.end() && old->second != bindings) {
            changed.insert(file); // it resolves through other directories or names now
        }
    }
    const auto needed = [&](int wd) { return next.contains(wd) || wake.contains(wd); };
    for (const auto& [wd, dir] : dirs_) {
        if (!needed(wd)) {
            ::inotify_rm_watch(fd_, wd);
        }
    }
    for (const int wd : ancestors_) {
        if (!needed(wd) && !dirs_.contains(wd)) {
            ::inotify_rm_watch(fd_, wd);
        }
    }
    std::erase_if(wake, [&](int wd) { return next.contains(wd); });
    dirs_ = std::move(next);
    ancestors_ = std::move(wake);
    bound_ = std::move(bound);
    incomplete_ = incomplete;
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

std::expected<bool, Error> FileWatcher::drain(Changed& changed) {
    alignas(inotify_event) std::array<char, std::size_t{16} * 1024> buffer{};
    bool moved = false;
    const auto report_all = [&](const Dir& dir) {
        for (const auto& [name, files] : dir.names) {
            changed.insert(files.begin(), files.end());
        }
    };
    for (int reads = 0; reads < kMaxReadsPerDrain; ++reads) {
        const auto n = ::read(fd_, buffer.data(), buffer.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN) { // == EWOULDBLOCK on Linux
                return moved;
            }
            return std::unexpected(io_error("file watcher read", errno));
        }
        std::size_t at = 0;
        while (at + sizeof(inotify_event) <= static_cast<std::size_t>(n)) {
            inotify_event event{};
            std::memcpy(&event, buffer.data() + at, sizeof(event));
            const std::string_view name_field{buffer.data() + at + sizeof(event), event.len};
            const std::string name{name_field.substr(0, name_field.find('\0'))};
            at += sizeof(event) + event.len;
            if ((event.mask & IN_Q_OVERFLOW) != 0) {
                // Events were lost: report every file, a reload is cheap.
                changed.insert(files_.begin(), files_.end());
                moved = true;
                continue;
            }
            const auto dir = dirs_.find(event.wd);
            if (dir == dirs_.end()) {
                moved = moved || ancestors_.contains(event.wd); // something appeared on the way
                continue;
            }
            if ((event.mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) != 0) {
                report_all(dir->second); // the directory went away: its files with it
                moved = true;
                continue;
            }
            if (const auto watched = dir->second.names.find(name);
                watched != dir->second.names.end()) {
                changed.insert(watched->second.begin(), watched->second.end());
                moved = true; // a dependency changed, even of a file already reported
            }
        }
    }
    return moved;
}

std::expected<void, Error> FileWatcher::collect(Changed& changed) {
    auto moved = drain(changed);
    if (!moved) {
        return std::unexpected(std::move(moved.error()));
    }
    // A touched entry may be a directory or link on some file's way: resolve them all again.
    if (*moved || incomplete_) {
        reconcile(changed);
    }
    return {};
}

std::expected<std::vector<fs::path>, Error> FileWatcher::wait(std::chrono::milliseconds timeout) {
    Changed changed;
    if (incomplete_) {
        reconcile(changed); // a missing directory may be back
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    // Until a watched file changes (events for other files in the dir don't count) or timeout.
    while (changed.empty()) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        auto ready = readable(std::max(left, std::chrono::milliseconds{0}));
        if (!ready) {
            return std::unexpected(std::move(ready.error()));
        }
        if (*ready) {
            if (auto read = collect(changed); !read) {
                return std::unexpected(std::move(read.error()));
            }
        }
        if (changed.empty() && std::chrono::steady_clock::now() >= deadline) {
            return std::vector<fs::path>{};
        }
    }
    // Keep collecting until the burst settles; every poll waits exactly until its report time.
    auto settled = settle(
        debounce_,
        [this](std::chrono::milliseconds left) { return readable(left); },
        [&] { return collect(changed); },
        [] { return std::chrono::steady_clock::now(); });
    if (!settled) {
        return std::unexpected(std::move(settled.error()));
    }
    return std::vector<fs::path>{changed.begin(), changed.end()};
}

} // namespace lol::config
