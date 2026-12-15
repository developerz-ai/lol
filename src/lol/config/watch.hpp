#pragma once

#include "lol/config/error.hpp"

#include <algorithm>
#include <chrono>
#include <expected>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace lol::config {

// How long a watched file must stay quiet before its change is reported.
inline constexpr std::chrono::milliseconds kDefaultDebounce{50};

// The debounce rule, apart from the kernel and the clock so it is tested with plain time points:
// a burst of events is reported once `quiet` passed with no further event, or `kMaxPeriods`
// quiet periods after its first event for a file that never stops changing. An isolated edit is
// reported one quiet period after its event.
class Debounce {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr int kMaxPeriods = 20;

    Debounce(std::chrono::milliseconds quiet, Clock::time_point first)
        : quiet_{quiet}, first_{first}, last_{first} {}

    // Another event of the burst arrived.
    void event(Clock::time_point at) { last_ = std::max(last_, at); }

    // When the burst is reported, unless another event arrives first.
    [[nodiscard]] Clock::time_point report_at() const {
        return std::min(last_ + quiet_, first_ + kMaxPeriods * quiet_);
    }

private:
    std::chrono::milliseconds quiet_;
    Clock::time_point first_;
    Clock::time_point last_;
};

// Collects a burst until it settles (see Debounce), starting at its first event. `ready(timeout)`
// waits up to `timeout` for another event (std::expected<bool, Error>), `collect()` reads what is
// pending (std::expected<void, Error>), `now()` is the clock. FileWatcher::wait runs it on inotify
// and steady_clock; tests run it on scripted events and a fake clock.
template <class Ready, class Collect, class Now>
[[nodiscard]] std::expected<void, Error>
settle(std::chrono::milliseconds quiet, Ready ready, Collect collect, Now now) {
    Debounce burst{quiet, now()};
    while (true) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(burst.report_at() - now());
        if (left <= std::chrono::milliseconds{0}) {
            return {};
        }
        auto got = ready(left);
        if (!got) {
            return std::unexpected(std::move(got.error()));
        }
        if (!*got) {
            return {}; // quiet until the report time
        }
        if (auto read = collect(); !read) {
            return std::unexpected(std::move(read.error()));
        }
        burst.event(now());
    }
}

// Watches files (config.toml, .mcp.json, ~/.lol/mcp.json) for edits, debounced: a burst of writes
// (an editor's save, `lol init`) is reported once. Linux inotify on directories, so atomic saves
// (write temp + rename) and files created later are seen. A file depends on every entry its path
// resolves through: each directory on the way, each symlink (in any component) and the final
// target, or the first missing directory that blocks the walk. All of them are watched and a
// change to any is reported under the path given. Watches follow inodes, so on any change to the
// structure the whole set is resolved again by path and reconciled with the kernel; a file whose
// dependencies moved is reported. A directory that cannot be watched yet has its nearest existing
// ancestor watched, so fd() wakes an event loop when it appears. Owns the inotify fd.
class FileWatcher {
public:
    [[nodiscard]] static std::expected<FileWatcher, Error>
    create(std::chrono::milliseconds debounce = kDefaultDebounce);

    FileWatcher(FileWatcher&& other) noexcept;
    FileWatcher& operator=(FileWatcher&& other) noexcept;
    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;
    ~FileWatcher();

    // Watches `file`; it may not exist yet, its directory must.
    [[nodiscard]] std::expected<void, Error> add(const std::filesystem::path& file);

    // Readable when an event is pending: hand it to an event loop, then call wait(0ms).
    [[nodiscard]] int fd() const { return fd_; }

    // Waits up to `timeout` for a watched file to change, then until the burst settles (see
    // Debounce). Returns the changed files (sorted, unique); empty on timeout.
    [[nodiscard]] std::expected<std::vector<std::filesystem::path>, Error>
    wait(std::chrono::milliseconds timeout);

private:
    using Changed = std::set<std::filesystem::path>;
    // Where a file's dependency is watched: a watch descriptor (-1: not watchable yet) and a name.
    using Binding = std::pair<int, std::string>;

    struct Dir {
        std::map<std::string, std::set<std::filesystem::path>> names; // name → files to report
    };

    FileWatcher(int fd, std::chrono::milliseconds debounce) : fd_{fd}, debounce_{debounce} {}

    // Resolves every file's dependencies by path and makes the kernel's watches match: watches
    // still needed keep their descriptor (same inode), new ones are added, the rest removed. A file
    // whose bindings changed is reported: it may read differently now.
    void reconcile(Changed& changed);

    // Watches the nearest existing ancestor of `dir` for creations; its descriptor, or -1.
    [[nodiscard]] int watch_ancestor(const std::filesystem::path& dir);

    // Reads pending events (a bounded number of reads); adds watched files that changed. True
    // when the structure may have changed (a watched directory went away, an ancestor woke, or
    // events were lost), so reconcile() must run even with nothing reported.
    [[nodiscard]] std::expected<bool, Error> drain(Changed& changed);

    // drain(), then reconcile() when anything was reported or the structure moved.
    [[nodiscard]] std::expected<void, Error> collect(Changed& changed);

    // Polls the fd; true when readable.
    [[nodiscard]] std::expected<bool, Error> readable(std::chrono::milliseconds timeout) const;

    int fd_ = -1;
    std::chrono::milliseconds debounce_;
    std::set<std::filesystem::path> files_; // the files added
    std::map<int, Dir> dirs_;               // descriptor → names watched in it
    std::set<int> ancestors_;               // watches that only wake fd()
    std::map<std::filesystem::path, std::vector<Binding>> bound_; // file → its dependencies
    bool incomplete_ = false; // a dependency's directory could not be watched yet
};

} // namespace lol::config
