#include "lol/app/data_copies.hpp"

#include "lol/config/private_dir.hpp"
#include "lol/store/backup.hpp"
#include "lol/tools/workers.hpp"

#include <unistd.h>

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <format>
#include <fstream>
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

// In the directory of a run: the lol that works on it, which need not be the one that made the
// copies. A run that is over has none.
constexpr std::string_view kOwner = ".lol";

void own(const fs::path& run) {
    std::ofstream(run / kOwner) << ::getpid();
}

bool still_runs(const fs::path& run) {
    pid_t pid = 0;
    std::ifstream(run / kOwner) >> pid;
    return pid > 0 && (::kill(pid, 0) == 0 || errno == EPERM);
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
    for (auto& one : out) {
        if (stop.stop_requested()) {
            break; // whoever asked for that throws them all away
        }
        if (!one.why_not.empty()) {
            continue;
        }
        const auto from = root / one.path;
        const auto to = dir / one.path;
        if (!fits(size_of(from))) {
            one.why_not = "the disk is nearly full";
        } else if (const auto error = config::create_private_dir(to.parent_path())) {
            one.why_not = error.message();
        } else if (const auto made = store::back_up(from, to, caps.wait); !made) {
            one.why_not = made.error().message;
            drop(to, under);
        } else {
            one.copy = to;
            own(dir);
        }
    }
    return out;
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
    for (const auto& one : copies) {
        if (const auto run = run_of(one.copy, under)) {
            own(*run);
            std::error_code gone; // settle() tells it
            fs::last_write_time(*run, fs::file_time_type::clock::now(), gone);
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
        if (!gone && !still_runs(it->path())) {
            ended.push_back({.at = at, .dir = it->path(), .size = size});
        }
    }
    std::ranges::sort(ended, {}, &Run::at);
    for (const auto& run : ended) {
        if (now - run.at <= kDataKept && all <= most) {
            break;
        }
        std::error_code gone;
        fs::remove_all(run.dir, gone);
        all -= run.size;
    }
}

} // namespace lol::app
