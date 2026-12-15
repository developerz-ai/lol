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
    , dirs_{std::move(other.dirs_)}
    , lost_{std::move(other.lost_)}
    , ancestors_{std::move(other.ancestors_)}
    , links_{std::move(other.links_)} {
}

FileWatcher& FileWatcher::operator=(FileWatcher&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = std::exchange(other.fd_, -1);
        debounce_ = other.debounce_;
        dirs_ = std::move(other.dirs_);
        lost_ = std::move(other.lost_);
        ancestors_ = std::move(other.ancestors_);
        links_ = std::move(other.links_);
    }
    return *this;
}

FileWatcher::~FileWatcher() {
    if (fd_ >= 0) {
        ::close(fd_); // closing the inotify fd removes every watch
    }
}

std::expected<void, Error>
FileWatcher::watch(const fs::path& dir, const std::string& name, const fs::path& report_as) {
    const int wd = ::inotify_add_watch(fd_, dir.c_str(), kDirEvents);
    if (wd < 0) {
        return std::unexpected(io_error(std::format("cannot watch {}", dir.string()), errno));
    }
    // The path may lead to a new directory now (the old one moved away or replaced): that
    // subscription no longer belongs to the old one.
    for (auto it = dirs_.begin(); it != dirs_.end();) {
        auto& [other_wd, other] = *it;
        const auto stale = other.names.find(name);
        if (other_wd == wd || !other.aliases.contains(dir) || stale == other.names.end()) {
            ++it;
            continue;
        }
        stale->second.erase(report_as);
        if (stale->second.empty()) {
            other.names.erase(stale);
        }
        if (other.names.empty()) {
            ::inotify_rm_watch(fd_, other_wd);
            it = dirs_.erase(it);
            continue;
        }
        other.aliases.erase(dir); // it is no longer reached by this path
        if (other.path == dir && !other.aliases.empty()) {
            other.path = *other.aliases.begin();
        }
        ++it;
    }
    auto& entry = dirs_[wd]; // the kernel returns the same wd for the same directory
    if (entry.path.empty()) {
        entry.path = dir; // re-armed by this path if it goes away
    }
    entry.aliases.insert(dir); // one directory can be reached by a link and by its real path
    entry.names[name].insert(report_as);
    return {};
}

namespace {

// Symlinks followed before giving up, as the kernel does (SYMLOOP_MAX).
constexpr int kMaxLinkDepth = 40;

// Follows a path the way the kernel does, one component at a time, and records every symlink it
// crosses, in a directory component (`current/config.toml` with `current` a link) or as the final
// entry, as a real directory plus a name, so each one can be watched. A directory component that
// does not exist blocks the walk as it blocks the kernel (`missing/../config.toml` cannot be
// opened): the walk ends there, at the name whose creation changes the answer. Gives up after
// kMaxLinkDepth links: a loop.
class Resolver {
public:
    // Every symlink crossed so far, in order.
    [[nodiscard]] const std::vector<fs::path>& crossed() const { return crossed_; }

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
    int budget_ = kMaxLinkDepth;
    bool blocked_ = false;
};

// The entries `file` resolves through, not counting itself: each symlink crossed on the way (in
// any component) and the final path, which may not exist yet, or the first missing directory that
// blocks the walk. Each hop is a name in a real directory that can be watched. Empty when nothing
// on the way is a symlink.
std::vector<fs::path> link_chain(const fs::path& file) {
    Resolver resolver;
    const auto end = resolver.full(file);
    std::vector<fs::path> hops;
    const auto add = [&](const fs::path& hop) {
        if (hop != file && std::ranges::find(hops, hop) == hops.end()) {
            hops.push_back(hop);
        }
    };
    std::ranges::for_each(resolver.crossed(), add);
    if (end) {
        add(*end);
    }
    // Directories on the way to a hop, below what the file's own directory shares with it: a
    // watch follows an inode, so `outer` moved away and recreated would leave `outer/inner`
    // watched at the old one. Watching each entry in its parent reports that, and the refresh
    // re-binds the hop by path.
    const auto& home = file.parent_path();
    const auto shared = [&](const fs::path& dir) {
        const auto [d, h] = std::ranges::mismatch(dir, home);
        return d == dir.end(); // `dir` is `home` or one of its ancestors
    };
    for (const auto& hop : std::vector<fs::path>{hops}) {
        for (auto dir = hop.parent_path(); !shared(dir) && dir.has_relative_path();
             dir = dir.parent_path()) {
            add(dir);
        }
    }
    return hops;
}

} // namespace

std::expected<void, Error> FileWatcher::add(const fs::path& file) {
    const auto absolute = file.is_absolute() ? file : fs::absolute(file);
    if (auto watched = watch(absolute.parent_path(), absolute.filename().string(), absolute);
        !watched) {
        return watched;
    }
    // A symlinked config is edited at its target: watch every hop of the chain too. The file is
    // tracked even when it is a regular file today, so it is followed once it becomes a symlink.
    Changed ignored;
    refresh_link(absolute, links_[absolute], ignored);
    return {};
}

void FileWatcher::refresh_link(const fs::path& file, Link& link, Changed& changed) {
    auto hops = link_chain(file);
    bool pending = false;
    for (const auto& hop : hops) {
        if (!watch(hop.parent_path(), hop.filename().string(), file)) {
            // Its directory is not there (yet): this hop is the last one. Wake when it, or a
            // parent on the way, appears; refresh_links() retries then.
            pending = true;
            watch_ancestor(hop);
            break;
        }
    }
    for (const auto& old : link.hops) {
        if (std::ranges::find(hops, old) == hops.end()) {
            unwatch(old, file);
        }
    }
    // Re-bind the file's own watch by path: a directory link in its path may have been
    // re-pointed or replaced, and an old hop that was the same directory shared its subscription.
    if (!watch(file.parent_path(), file.filename().string(), file)) {
        pending = true;
        watch_ancestor(file);
    }
    if (link.pending && !pending) {
        changed.insert(file); // the target's directory appeared; it may be written already
    }
    link.hops = std::move(hops);
    link.pending = pending;
}

void FileWatcher::unwatch(const fs::path& hop, const fs::path& report_as) {
    if (hop == report_as) {
        return; // the primary subscription is never removed
    }
    for (auto it = dirs_.begin(); it != dirs_.end(); ++it) {
        auto& [wd, dir] = *it;
        const auto name = dir.names.find(hop.filename().string());
        if (!dir.aliases.contains(hop.parent_path()) || name == dir.names.end()) {
            continue;
        }
        name->second.erase(report_as);
        if (name->second.empty()) {
            dir.names.erase(name);
        }
        if (dir.names.empty()) {
            ::inotify_rm_watch(fd_, wd);
            dirs_.erase(it);
        }
        return;
    }
}

void FileWatcher::refresh_links(Changed& changed) {
    // A change to any hop is reported under the file: the chain may be re-pointed, replaced, or
    // no longer a symlink. A pending chain is retried on every event.
    for (auto& [file, link] : links_) {
        if (link.pending || changed.contains(file)) {
            refresh_link(file, link, changed);
        }
    }
}

void FileWatcher::watch_ancestor(const fs::path& dir) {
    std::error_code ec;
    auto at = dir.parent_path();
    while (!at.empty() && !fs::is_directory(at, ec) && at.has_parent_path() &&
           at.parent_path() != at) {
        at = at.parent_path();
    }
    // IN_MASK_ADD: the ancestor may be a watched directory too; keep its events.
    const int wd =
        ::inotify_add_watch(fd_, at.c_str(), IN_CREATE | IN_MOVED_TO | IN_ONLYDIR | IN_MASK_ADD);
    if (wd >= 0 && !dirs_.contains(wd)) {
        ancestors_.insert(wd);
    }
}

void FileWatcher::report_all(const Dir& dir, Changed& changed) {
    for (const auto& [name, paths] : dir.names) {
        changed.insert(paths.begin(), paths.end());
    }
}

void FileWatcher::rearm(Changed& changed) {
    std::erase_if(lost_, [&](Dir& dir) {
        const int wd = ::inotify_add_watch(fd_, dir.path.c_str(), kDirEvents);
        if (wd < 0) {
            watch_ancestor(dir.path); // wake fd() when it, or a parent on the way, comes back
            return false;
        }
        report_all(dir, changed); // its files may have changed while it was away
        ancestors_.erase(wd);
        auto& entry = dirs_[wd];
        if (entry.path.empty()) {
            entry.path = dir.path;
        }
        entry.aliases.insert(dir.aliases.begin(), dir.aliases.end());
        for (auto& [name, paths] : dir.names) {
            entry.names[name].insert(paths.begin(), paths.end());
        }
        return true;
    });
    const bool waiting = !lost_.empty() || std::ranges::any_of(links_, [](const auto& l) {
        return l.second.pending;
    });
    if (!waiting) {
        for (const int wd : ancestors_) {
            if (!dirs_.contains(wd)) {
                ::inotify_rm_watch(fd_, wd);
            }
        }
        ancestors_.clear();
    }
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

std::expected<void, Error> FileWatcher::drain(Changed& changed) {
    alignas(inotify_event) std::array<char, std::size_t{16} * 1024> buffer{};
    for (int reads = 0; reads < kMaxReadsPerDrain; ++reads) {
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
            std::memcpy(&event, buffer.data() + at, sizeof(event));
            const std::string_view name_field{buffer.data() + at + sizeof(event), event.len};
            const std::string name{name_field.substr(0, name_field.find('\0'))};
            at += sizeof(event) + event.len;
            if ((event.mask & IN_Q_OVERFLOW) != 0) {
                // Events were lost: report every watched file, a reload is cheap.
                for (const auto& [wd, dir] : dirs_) {
                    report_all(dir, changed);
                }
                continue;
            }
            const auto dir = dirs_.find(event.wd);
            if (dir == dirs_.end()) {
                continue;
            }
            if ((event.mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) != 0) {
                // The directory is gone (or moved, so the watch follows the wrong inode): report
                // its files and re-arm by path when it is back.
                report_all(dir->second, changed);
                if ((event.mask & IN_IGNORED) == 0) {
                    ::inotify_rm_watch(fd_, event.wd);
                }
                watch_ancestor(dir->second.path);
                lost_.push_back(std::move(dir->second));
                dirs_.erase(dir);
                continue;
            }
            if (const auto watched = dir->second.names.find(name);
                watched != dir->second.names.end()) {
                changed.insert(watched->second.begin(), watched->second.end());
            }
        }
    }
    return {};
}

std::expected<std::vector<fs::path>, Error> FileWatcher::wait(std::chrono::milliseconds timeout) {
    Changed changed;
    rearm(changed);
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
            if (auto read = drain(changed); !read) {
                return std::unexpected(std::move(read.error()));
            }
            rearm(changed);
            refresh_links(changed);
        }
        if (changed.empty() && std::chrono::steady_clock::now() >= deadline) {
            return std::vector<fs::path>{};
        }
    }
    // Keep collecting until the burst settles; every poll waits exactly until its report time.
    auto settled = settle(
        debounce_,
        [this](std::chrono::milliseconds left) { return readable(left); },
        [&]() -> std::expected<void, Error> {
            if (auto read = drain(changed); !read) {
                return read;
            }
            rearm(changed);
            refresh_links(changed);
            return {};
        },
        [] { return std::chrono::steady_clock::now(); });
    if (!settled) {
        return std::unexpected(std::move(settled.error()));
    }
    return std::vector<fs::path>{changed.begin(), changed.end()};
}

} // namespace lol::config
