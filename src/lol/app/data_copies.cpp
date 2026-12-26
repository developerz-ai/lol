#include "lol/app/data_copies.hpp"

#include "lol/app/log.hpp"
#include "lol/config/private_dir.hpp"
#include "lol/store/backup.hpp"
#include "lol/store/process.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/workers.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <expected>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

// `20261223-100000-<pid>-<n>`: no two runs share one.
std::string new_name() {
    static std::atomic<int> made{0};
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return std::format("{:%Y%m%d-%H%M%S}-{}-{}", now, ::getpid(), ++made);
}

// Before the name of a run's directory while it is deleted. One that is there later was left by a
// lol that was killed.
constexpr std::string_view kGoing = ".gone-";
// Before that of one that a build of v1.11 was making. It took a moment, and said whose it is.
constexpr std::string_view kMaking = ".";
constexpr std::chrono::minutes kMoment{5};

// Waits for, then holds, the flock of `under` until destroyed: no lol takes a directory away while
// another one makes it or goes on with its run. Held for a moment only, never while files are read
// or deleted. The directory itself is locked, so no file is left behind. Where a filesystem cannot
// do that (NFS), it goes on without, and logs it.
tools::UniqueFd lock(const fs::path& under) {
    tools::UniqueFd fd(::open(under.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!fd && errno == ENOENT) {
        return fd; // nor a directory in it
    }
    int locked = fd ? ::flock(fd.get(), LOCK_EX) : -1;
    while (locked != 0 && errno == EINTR) {
        locked = ::flock(fd.get(), LOCK_EX);
    }
    if (locked != 0) {
        log::warn("data copies: cannot lock {}: {}",
                  under.string(),
                  std::generic_category().message(errno));
    }
    return fd;
}

// In the directory of a run: the lol that works on it, which need not be the one that made the
// copies, by its pid and when it started, as another program may have the pid by now. (A lol before
// v1.11 wrote the pid alone.) A run that is over has none.
constexpr std::string_view kOwner = ".lol";

std::expected<void, std::string> own(const fs::path& run) {
    const auto self = store::self();
    return tools::write_private(run / kOwner, std::format("{} {}\n", self.pid, self.start));
}

store::ProcessId owner_of(const fs::path& run) {
    store::ProcessId owner;
    std::ifstream(run / kOwner) >> owner.pid >> owner.start;
    return owner;
}

bool still_runs(const fs::path& run) {
    return store::alive(owner_of(run));
}

// Makes the directory of a run, which says whose it is before any other lol looks at it.
std::expected<void, std::string> make_run(const fs::path& dir) {
    if (const auto error = config::create_private_dir(dir.parent_path())) {
        return std::unexpected(error.message());
    }
    const auto locked = lock(dir.parent_path());
    if (const auto error = config::create_private_dir(dir)) {
        return std::unexpected(error.message());
    }
    return own(dir);
}

// The directory that a run has under `under`, by one of its copies. nullopt: there is no copy, or
// it lies elsewhere (`~/.lol` was moved since), which is nothing of lol's to write or delete.
std::optional<fs::path> run_of(const fs::path& copy, const fs::path& under) {
    const auto inside = copy.lexically_relative(under);
    if (copy.empty() || inside.empty() || *inside.begin() == "..") {
        return std::nullopt;
    }
    return under / *inside.begin();
}

// Deletes `file` and the directories above it that it leaves empty, up to `top`, which stays.
void drop(const fs::path& file, const fs::path& top) {
    std::error_code error; // a directory with another copy in it is not empty: it stays
    fs::remove(file, error);
    for (auto dir = file.parent_path(); dir != top && !error; dir = dir.parent_path()) {
        fs::remove(dir, error);
    }
}

std::uintmax_t size_of(const fs::path& file) {
    std::uintmax_t all = 0;
    for (const auto* const part : {"", "-wal"}) {
        std::error_code error;
        const auto size = fs::file_size(file.string() + part, error);
        all += error ? 0 : size;
    }
    return all;
}

std::uintmax_t size_below(const fs::path& dir) {
    std::uintmax_t all = 0;
    std::error_code error;
    fs::recursive_directory_iterator it(dir, error);
    for (const fs::recursive_directory_iterator end; !error && it != end; it.increment(error)) {
        std::error_code of_entry;
        const auto size = it->is_regular_file(of_entry) ? it->file_size(of_entry) : 0;
        all += of_entry ? 0 : size;
    }
    return all;
}

} // namespace

std::vector<DataCopy> copy_data(const fs::path& under,
                                const fs::path& root,
                                const std::vector<std::string>& paths,
                                const DataCaps& caps,
                                const std::stop_token& stop) {
    std::vector<DataCopy> out;
    if (paths.empty()) {
        return out;
    }
    std::uintmax_t all = 0;
    for (const auto& path : paths) {
        DataCopy one{.path = path, .copy = {}};
        const auto size = size_of(root / path);
        if (size > caps.file) {
            one.why_not = std::format("larger than {} MB", caps.file >> 20U);
        } else if (all + size > caps.all) {
            one.why_not = std::format("more than {} MB in all", caps.all >> 20U);
        } else {
            all += size;
        }
        out.push_back(std::move(one));
    }
    prune_data_copies(
        under, fs::file_time_type::clock::now(), caps.kept - std::min(caps.kept, all));
    const auto fits = [&](std::uintmax_t size) {
        std::error_code error;
        const auto disk = fs::space(under.parent_path(), error);
        return error || (disk.available > size && disk.available - size >= caps.free);
    };
    const auto dir = under / new_name();
    // Whose it is comes first, or another lol that makes room takes a large copy away half made.
    std::string no_place;
    if (std::ranges::any_of(out, [](const DataCopy& one) { return one.why_not.empty(); })) {
        if (const auto made = make_run(dir); !made) {
            no_place = made.error();
        }
    }
    for (auto& one : out) {
        if (stop.stop_requested()) {
            break; // whoever asked for that throws them all away
        }
        if (!one.why_not.empty()) {
            continue;
        }
        const auto from = root / one.path;
        const auto to = dir / one.path;
        if (!no_place.empty()) {
            one.why_not = no_place;
        } else if (!fits(size_of(from))) {
            one.why_not = "the disk is nearly full";
        } else if (const auto error = config::create_private_dir(to.parent_path())) {
            one.why_not = error.message();
        } else if (const auto made = store::back_up(from, to, caps.wait); !made) {
            one.why_not = made.error().message;
            drop(to, dir);
        } else {
            one.copy = to;
        }
    }
    if (std::ranges::all_of(out, [](const DataCopy& one) { return one.copy.empty(); })) {
        drop(dir / kOwner, under);
    }
    return out;
}

namespace {

// Where the copy of a database lies, by its path.
std::map<std::string, std::string> by_path(const std::vector<DataCopy>& copies) {
    std::map<std::string, std::string> out;
    for (const auto& one : copies) {
        if (!one.copy.empty()) {
            out.emplace(one.path, one.copy.string());
        }
    }
    return out;
}

} // namespace

boost::asio::awaitable<std::vector<DataChange>>
data_changed_since(boost::asio::any_io_executor pool,
                   std::optional<DataFiles> before,
                   std::vector<DataCopy> copies,
                   fs::path root) {
    if (!before) {
        co_return std::vector<DataChange>{};
    }
    std::stop_token asked;
    // It uses what this coroutine holds: offload() waits for it, cancelled or not.
    auto changed = co_await tools::offload(pool, [&](const std::stop_token& stop) {
        asked = stop;
        return data_changed(*before, root, by_path(copies), stop);
    });
    if (asked.stop_requested()) { // not all of it was read
        throw boost::system::system_error(boost::asio::error::operation_aborted);
    }
    co_return changed;
}

boost::asio::awaitable<std::string> data_rows_since(boost::asio::any_io_executor pool,
                                                    std::optional<DataFiles> before,
                                                    std::vector<DataCopy> copies,
                                                    fs::path root) {
    const auto changed = co_await data_changed_since(pool, before, copies, root);
    co_return data_rows(changed, by_path(copies), !before || before->whole);
}

boost::asio::awaitable<DataBefore>
data_before(boost::asio::any_io_executor pool, fs::path under, fs::path root) {
    std::stop_token asked;
    auto found = co_await tools::offload(pool, [&](const std::stop_token& stop) {
        asked = stop;
        DataBefore before{.files = data_files(root), .copies = {}};
        std::vector<std::string> paths;
        for (const auto& file : before.files.files) {
            paths.push_back(file.path);
        }
        before.copies = copy_data(under, root, paths, {}, stop);
        return before;
    });
    if (asked.stop_requested()) { // offload has used the stop up: whoever asked would go on
        (void)settle(under, found.copies, {}, true);
        throw boost::system::system_error(boost::asio::error::operation_aborted);
    }
    co_return found;
}

void keep_copies(const fs::path& under, const std::vector<DataCopy>& copies) {
    std::set<fs::path> runs; // one, but for a run that went on without some of them
    for (const auto& one : copies) {
        if (auto run = run_of(one.copy, under)) {
            runs.insert(std::move(*run));
        }
    }
    const auto locked = lock(under);
    for (const auto& run : runs) {
        std::error_code gone; // settle() tells it
        fs::last_write_time(run, fs::file_time_type::clock::now(), gone);
        if (gone || owner_of(run) == store::self()) {
            continue;
        }
        if (const auto owned = own(run); !owned) {
            log::warn("data copies: {}", owned.error());
        }
    }
}

std::vector<DataCopy> settle(const fs::path& under,
                             const std::vector<DataCopy>& copies,
                             const std::vector<std::string>& changed,
                             bool over) {
    keep_copies(under, copies);
    std::vector<DataCopy> out;
    for (const auto& one : copies) {
        std::error_code error;
        const auto run = run_of(one.copy, under);
        if (over && run) {
            fs::remove(*run / kOwner, error);
        }
        if (std::ranges::find(changed, one.path) == changed.end()) {
            if (over && run) {
                drop(one.copy, under);
            }
            continue;
        }
        out.push_back(one);
        if (!one.copy.empty() && !fs::exists(one.copy, error)) { // the run lay stopped for long
            out.back().copy.clear();
            out.back().why_not =
                std::format("deleted, as lol keeps them for {} days, {} GB at most",
                            kDataKept.count(),
                            DataCaps{}.kept >> 30U);
        }
    }
    return out;
}

std::string copies_text(const std::vector<DataCopy>& told) {
    std::vector<const DataCopy*> copied;
    std::string without;
    for (const auto& one : told) {
        if (one.copy.empty()) {
            without += std::format("\n  No copy of {}: {}.", one.path, one.why_not);
        } else {
            copied.push_back(&one);
        }
    }
    if (copied.empty()) {
        return without;
    }
    auto where = copied.front()->copy.string();
    if (copied.size() > 1) { // `<directory of the run>/<path>`, each of them
        where.resize(where.size() - copied.front()->path.size());
    }
    return std::format("\n  As {} before: {}", copied.size() > 1 ? "they were" : "it was", where) +
           without;
}

void prune_data_copies(const fs::path& under, fs::file_time_type now, std::uintmax_t most) {
    struct Run {
        bool whole = true; // false: what a killed lol left of it
        fs::file_time_type at;
        fs::path dir;
        std::uintmax_t size = 0;
    };

    std::vector<Run> ended;
    std::uintmax_t all = 0;
    std::error_code error;
    fs::directory_iterator it(under, error);
    for (const fs::directory_iterator end; !error && it != end; it.increment(error)) {
        std::error_code gone; // another lol's to prune
        const auto at = fs::last_write_time(it->path(), gone);
        const auto size = size_below(it->path());
        all += size;
        const auto name = it->path().filename().string();
        const bool whole = !name.starts_with(kMaking);
        const bool made = whole || now - at > kMoment;
        if (!gone && (name.starts_with(kGoing) || (made && !still_runs(it->path())))) {
            ended.push_back({.whole = whole, .at = at, .dir = it->path(), .size = size});
        }
    }
    std::ranges::sort(ended, {}, [](const Run& run) { return std::pair(run.whole, run.at); });
    for (const auto& run : ended) {
        if (run.whole && now - run.at <= kDataKept && all <= most) {
            break;
        }
        std::error_code gone;
        auto going = run.dir;
        if (run.whole) {
            const auto locked = lock(under);
            if (still_runs(run.dir) || fs::last_write_time(run.dir, gone) != run.at || gone) {
                continue; // one went on with it since it was looked at, and may be through already
            }
            going = under / (std::string(kGoing) + run.dir.filename().string());
            fs::rename(run.dir, going, gone);
        }
        if (!gone) { // else another lol was first
            fs::remove_all(going, gone);
        }
        all -= run.size;
    }
}

} // namespace lol::app
