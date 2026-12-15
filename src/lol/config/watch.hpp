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
// (an editor's save, `lol init`) is reported once. Linux inotify on the parent directory, so
// atomic saves (write temp + rename) and files created later are seen; a symlinked file is also
// watched at every hop of its chain and its target (followed when any hop is re-pointed, also into
// a directory created later) and reported under the path given. A watched
// directory that is deleted or moved away is re-armed by path when it comes back, and its nearest
// ancestor is watched meanwhile, so fd() wakes an event loop then. Owns the inotify fd.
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

    struct Dir {
        std::filesystem::path path;              // the first path watched; re-armed by it
        std::set<std::filesystem::path> aliases; // every path it was watched under
        std::map<std::string, std::set<std::filesystem::path>> names; // name → paths to report
    };

    struct Link {
        std::vector<std::filesystem::path> hops; // symlinks after the file, then its target
        bool pending = false; // a hop's directory is missing; its nearest ancestor is watched
    };

    FileWatcher(int fd, std::chrono::milliseconds debounce) : fd_{fd}, debounce_{debounce} {}

    [[nodiscard]] std::expected<void, Error> watch(const std::filesystem::path& dir,
                                                   const std::string& name,
                                                   const std::filesystem::path& report_as);

    // Reads pending events (a bounded number of reads); adds watched files that changed.
    [[nodiscard]] std::expected<void, Error> drain(Changed& changed);

    // Re-arms directories that went away, once they exist again; reports their files. While one
    // is missing, its nearest existing ancestor is watched so fd() wakes when it comes back.
    void rearm(Changed& changed);
    void watch_ancestor(const std::filesystem::path& dir);

    // Re-resolves a file's symlink chain when it changed or is pending, moving the hop watches;
    // reports the file when a pending chain resolves.
    void refresh_links(Changed& changed);
    void refresh_link(const std::filesystem::path& file, Link& link, Changed& changed);
    void unwatch(const std::filesystem::path& hop, const std::filesystem::path& report_as);

    // Polls the fd; true when readable.
    [[nodiscard]] std::expected<bool, Error> readable(std::chrono::milliseconds timeout) const;

    static void report_all(const Dir& dir, Changed& changed);

    int fd_ = -1;
    std::chrono::milliseconds debounce_;
    std::map<int, Dir> dirs_; // watch descriptor → directory and the names watched in it
    std::vector<Dir> lost_;   // directories deleted or moved away, waiting to come back
    std::set<int> ancestors_; // watches that only wake fd() while a directory is lost
    std::map<std::filesystem::path, Link> links_; // file → its watched symlink chain
};

} // namespace lol::config
