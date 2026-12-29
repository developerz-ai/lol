#include "lol/agent/user_work.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/open_work.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::agent {

namespace fs = std::filesystem;

namespace {

// No optional locks: a plain status writes the index back. No renames: one path per record.
constexpr std::string_view kStatus =
    "git --no-optional-locks status --porcelain -z --no-renames --untracked-files={} 2>/dev/null";

void too_many(guards::UserWork& work, std::size_t limit) {
    work.files.clear();
    work.incomplete = std::format("more than {} uncommitted files", limit);
}

std::vector<guards::UserFile> listed(std::string_view status) {
    std::vector<guards::UserFile> out;
    while (!status.empty()) {
        const auto record = status.substr(0, status.find('\0'));
        status.remove_prefix(std::min(status.size(), record.size() + 1));
        if (record.size() > 3) {
            out.push_back({.path = std::string(record.substr(3)),
                           .hash = {},
                           .untracked = record.starts_with("??")});
        }
    }
    return out;
}

void every_file(guards::UserWork& work, std::size_t limit) {
    std::error_code ec;
    const auto options = fs::directory_options::skip_permission_denied;
    const auto give_up = [&work, limit] {
        work.files.clear();
        work.incomplete =
            std::format("git lists nothing here, and there are more than {} files", limit);
    };
    std::size_t seen = 0; // directories too: a tree of empty ones is walked no further
    for (fs::recursive_directory_iterator it(work.root, options, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code unknown;
        if (it->symlink_status(unknown).type() == fs::file_type::directory) {
            if (++seen > 10 * limit) {
                give_up();
                return;
            }
            if (it->path() == work.root / "tmp" / "lol") {
                it.disable_recursion_pending(); // lol's own scratch
            }
            continue;
        }
        if (work.files.size() == limit) {
            give_up();
            return;
        }
        work.files.push_back({.path = it->path().lexically_relative(work.root).string(),
                              .hash = {},
                              .untracked = true});
    }
    if (ec) {
        work.files.clear();
        work.incomplete =
            std::format("git lists nothing here, and neither can lol: {}", ec.message());
    }
}

void hash_files(guards::UserWork& work, const UserWorkLimits& limits) {
    const auto until = std::chrono::steady_clock::now() + limits.time;
    std::uint64_t left = limits.hashed;
    for (auto& file : work.files) {
        if (std::chrono::steady_clock::now() > until) {
            return;
        }
        const auto path = work.root / file.path;
        std::error_code ec;
        const auto type = fs::symlink_status(path, ec).type();
        if (type == fs::file_type::directory) {
            continue;
        }
        if (type == fs::file_type::regular) {
            const auto size = fs::file_size(path, ec);
            if (ec || size > left) {
                continue;
            }
            left -= size;
        }
        file.hash = entry_fingerprint(path);
    }
}

// A submodule by its commit and what is open in it: what the run adds there is not the user's.
boost::asio::awaitable<void>
hash_submodules(Shell& shell, guards::UserWork& work, UserWorkLimits limits) {
    const auto until = std::chrono::steady_clock::now() + limits.time;
    for (auto& file : work.files) {
        std::error_code ec;
        if (file.hash || file.untracked ||
            !fs::is_directory(fs::symlink_status(work.root / file.path, ec))) {
            continue;
        }
        if (std::chrono::steady_clock::now() > until) {
            co_return;
        }
        const auto below = co_await submodule_work(shell, work.root / file.path, limits.hashed);
        if (below.whole && !below.commit.empty()) {
            file.hash = below.hash;
        }
    }
}

// When the entry last changed, its name and place included: an edit, but also a move into place.
std::int64_t changed_ns(const fs::path& path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        return 0;
    }
    return static_cast<std::int64_t>(st.st_ctim.tv_sec) * 1'000'000'000 + st.st_ctim.tv_nsec;
}

} // namespace

OwnOutput::OwnOutput() {
    for (const int fd : {STDOUT_FILENO, STDERR_FILENO}) {
        struct stat st{};
        if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
            files_.push_back({.device = static_cast<std::uint64_t>(st.st_dev), .inode = st.st_ino});
        }
    }
}

bool OwnOutput::holds(const fs::path& file) const {
    struct stat st{};
    return !files_.empty() && ::lstat(file.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
           std::ranges::contains(
               files_, Id{.device = static_cast<std::uint64_t>(st.st_dev), .inode = st.st_ino});
}

std::int64_t wall_clock_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void add_later(guards::UserWork& record, const guards::UserWork& now, std::size_t limit) {
    if (record.incomplete.empty()) {
        record.incomplete = now.incomplete;
    }
    if (record.as_of == 0 || !record.incomplete.empty() || record.root != now.root) {
        return;
    }
    for (const auto& file : now.files) {
        // A path that is gone has no time of its own: its directory's says when.
        const auto path = now.root / file.path;
        if (std::max(changed_ns(path), file.hash == 0 ? changed_ns(path.parent_path()) : 0) <=
            record.as_of) {
            continue;
        }
        const auto at =
            std::ranges::lower_bound(record.files, file.path, {}, &guards::UserFile::path);
        if (at != record.files.end() && at->path == file.path) {
            *at = file;
        } else {
            record.files.insert(at, file);
        }
    }
    if (record.files.size() > limit) {
        too_many(record, limit);
    }
}

guards::UserWork carried(guards::UserWork record, guards::UserWork now) {
    if (record.as_of == 0 || !record.incomplete.empty() || !now.incomplete.empty() ||
        record.root != now.root) {
        return now;
    }
    add_later(record, now);
    std::erase_if(record.files, [&now](const guards::UserFile& file) {
        return now.find(file.path) == nullptr &&
               std::ranges::none_of(now.files, [&file](const guards::UserFile& dirty) {
                   return file.path.ends_with('/') && dirty.path.starts_with(file.path);
               });
    });
    return record;
}

boost::asio::awaitable<guards::UserWork>
record_user_work(Shell& shell, fs::path cwd, UserWorkLimits limits) {
    std::error_code ec;
    auto real = fs::weakly_canonical(cwd, ec);
    guards::UserWork work{.root = ec ? cwd : std::move(real), .files = {}, .incomplete = {}};
    auto top = co_await shell.run("git rev-parse --show-toplevel 2>/dev/null", cwd);
    if (!top) {
        work.incomplete = "git: " + top.error();
        co_return work;
    }
    if (top->exit_code != 0) {
        every_file(work, limits.files);
        std::ranges::sort(work.files, {}, &guards::UserFile::path);
        co_return work;
    }
    // Only the terminating newline goes: a root may end in a space.
    if (top->output.ends_with('\n')) {
        top->output.pop_back();
    }
    work.root = top->output;
    for (const std::string_view untracked : {"all", "normal"}) {
        const auto status = co_await shell.run(std::format(kStatus, untracked), cwd);
        if (!status || status->exit_code != 0) {
            work.incomplete = status ? std::format("git status: exit {}", status->exit_code)
                                     : "git status: " + status.error();
            co_return work;
        }
        if (status->truncated) {
            if (untracked == "all") {
                continue; // untracked directories as one may fit
            }
            // The files past the cut would count as the run's: no list beats a short one.
            work.incomplete = "git status: its output was cut at the cap";
            co_return work;
        }
        work.files = listed(status->output);
        if (work.files.size() <= limits.files) {
            std::ranges::sort(work.files, {}, &guards::UserFile::path);
            hash_files(work, limits);
            co_await hash_submodules(shell, work, limits);
            co_return work;
        }
    }
    too_many(work, limits.files);
    co_return work;
}

} // namespace lol::agent
