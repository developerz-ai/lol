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
#include <string_view>
#include <system_error>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

// `20261223-100000-<pid>-<n>`: no two runs share one, and it says whose it is.
std::string new_name() {
    static std::atomic<int> made{0};
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return std::format("{:%Y%m%d-%H%M%S}-{}-{}", now, ::getpid(), ++made);
}

bool still_runs(std::string_view name) {
    const auto stamp = name.find('-', name.find('-') + 1);
    if (stamp == std::string_view::npos) {
        return false;
    }
    const auto rest = name.substr(stamp + 1);
    pid_t pid = 0;
    const auto [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), pid);
    return error == std::errc{} && pid > 0 && (::kill(pid, 0) == 0 || errno == EPERM);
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

} // namespace

std::vector<DataCopy> copy_data(const fs::path& under,
                                const fs::path& root,
                                const std::vector<std::string>& paths,
                                const DataCaps& caps,
                                const std::stop_token& stop) {
    const auto dir = under / new_name();
    std::vector<DataCopy> out;
    std::uintmax_t all = 0;
    for (const auto& path : paths) {
        if (stop.stop_requested()) {
            break;
        }
        DataCopy one{.path = path, .copy = dir / path};
        const auto size = size_of(root / path);
        if (size > caps.file) {
            one.why_not = std::format("larger than {} MB", caps.file >> 20U);
        } else if (all + size > caps.all) {
            one.why_not = std::format("more than {} MB in all", caps.all >> 20U);
        } else if (const auto error = config::create_private_dir(one.copy.parent_path())) {
            one.why_not = error.message();
        } else if (const auto made = store::back_up(root / path, one.copy, caps.wait); !made) {
            one.why_not = made.error().message;
            drop(one.copy, under);
        } else {
            all += size;
        }
        if (!one.why_not.empty()) {
            one.copy.clear();
        }
        out.push_back(std::move(one));
    }
    return out;
}

boost::asio::awaitable<std::vector<DataCopy>> copy_data_on(boost::asio::any_io_executor pool,
                                                           fs::path under,
                                                           fs::path root,
                                                           std::vector<std::string> paths) {
    std::stop_token asked;
    auto copies = co_await tools::offload(pool, [&](const std::stop_token& stop) {
        asked = stop;
        return copy_data(under, root, paths, {}, stop);
    });
    if (asked.stop_requested()) { // offload has used the stop up: whoever asked would go on
        (void)settle(under, copies, {}, true);
        throw boost::system::system_error(boost::asio::error::operation_aborted);
    }
    co_return copies;
}

std::vector<DataCopy> settle(const fs::path& under,
                             const std::vector<DataCopy>& copies,
                             const std::vector<std::string>& changed,
                             bool over) {
    std::vector<DataCopy> out;
    for (const auto& one : copies) {
        if (std::ranges::find(changed, one.path) == changed.end()) {
            if (over && !one.copy.empty()) {
                drop(one.copy, under);
            }
            continue;
        }
        out.push_back(one);
        std::error_code error;
        if (!one.copy.empty() && !fs::exists(one.copy, error)) { // the run lay stopped for long
            out.back().copy.clear();
            out.back().why_not = std::format("deleted after {} days", kDataKept.count());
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

void prune_data_copies(const fs::path& under, fs::file_time_type now) {
    std::error_code error;
    for (const auto& run : fs::directory_iterator(under, error)) {
        std::error_code of_entry; // one that is gone meanwhile was another lol's to prune
        const auto at = fs::last_write_time(run.path(), of_entry);
        if (!of_entry && now - at > kDataKept && !still_runs(run.path().filename().string())) {
            fs::remove_all(run.path(), of_entry);
        }
    }
}

} // namespace lol::app
