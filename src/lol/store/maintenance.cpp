#include "lol/store/maintenance.hpp"

#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/sql.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::store {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kStampKey = "maintenance_at";

// mtime without following a symlink: a link in scratch is judged (and removed) itself.
std::optional<TimePoint> modified(const fs::path& path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        return std::nullopt;
    }
    return TimePoint{std::chrono::seconds{st.st_mtim.tv_sec}};
}

bool exists(const fs::path& path) {
    std::error_code ec;
    return fs::exists(path, ec);
}

// True only when the path is known to be absent: an unreadable parent (EACCES) is not "gone".
bool known_absent(const fs::path& path) {
    std::error_code ec;
    return fs::status(path, ec).type() == fs::file_type::not_found;
}

// A real directory, not a symlink to one.
bool real_dir(const fs::path& path) {
    std::error_code ec;
    return fs::symlink_status(path, ec).type() == fs::file_type::directory;
}

// Deletes entries older than `cutoff` under `root`, then empty dirs below it. Never follows a
// directory symlink, so nothing outside `root` is reachable.
Result<int> sweep_old(const fs::path& root, TimePoint cutoff) {
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(root, ec))) {
        return 0;
    }
    std::vector<fs::path> files;
    std::vector<fs::path> dirs;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const auto type = it->symlink_status(ec).type();
        if (type == fs::file_type::directory) {
            dirs.push_back(it->path());
        } else if (const auto at = modified(it->path()); at && *at < cutoff) {
            files.push_back(it->path());
        }
    }
    if (ec) {
        return fail(Code::io, std::format("cannot walk {}: {}", root.string(), ec.message()));
    }
    int removed = 0;
    for (const fs::path& file : files) {
        if (!fs::remove(file, ec) || ec) {
            return fail(Code::io, std::format("cannot remove {}: {}", file.string(), ec.message()));
        }
        ++removed;
    }
    // Deepest first, so a dir emptied by its children's removal goes too.
    std::ranges::sort(dirs, std::ranges::greater{}, [](const fs::path& p) {
        return std::ranges::distance(p.begin(), p.end());
    });
    for (const fs::path& dir : dirs) {
        if (fs::is_empty(dir, ec) && !ec) {
            fs::remove(dir, ec);
        }
        ec.clear();
    }
    return removed;
}

// The files of a directory that holds only what undo writes (contracts § 12): `<n>.json` records
// and their `<n>` copies. Empty when anything else is in it: the directory is not provably lol's.
std::vector<fs::path> snapshot_files(const fs::path& dir) {
    if (!real_dir(dir)) {
        return {};
    }
    std::vector<fs::path> files;
    std::set<std::string> records;
    std::set<std::string> copies;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const auto& path = entry.path();
        const auto number = path.stem().string();
        if (!fs::is_regular_file(entry.symlink_status(ec)) || number.empty() ||
            !std::ranges::all_of(number, [](char c) { return c >= '0' && c <= '9'; })) {
            return {};
        }
        if (path.extension() == ".json") {
            std::ifstream in(path, std::ios::binary);
            const std::string text{std::istreambuf_iterator<char>(in), {}};
            if (!text.starts_with("{\"agent\":") || !text.contains("\"step\":") ||
                !text.contains("\"path\":")) {
                return {};
            }
            records.insert(number);
        } else if (path.extension().empty()) {
            copies.insert(number);
        } else {
            return {};
        }
        files.push_back(path);
    }
    return !ec && std::ranges::includes(records, copies) ? files : std::vector<fs::path>{};
}

} // namespace

Maintenance::Maintenance(Db& db, Paths paths, Now now)
    : db_(&db), paths_(std::move(paths)), now_(std::move(now)) {
}

Result<bool> Maintenance::claim() {
    auto stamp = kv::get(*db_, kStampKey);
    if (!stamp) {
        return std::unexpected(stamp.error());
    }
    const TimePoint now = now_();
    const std::optional<std::string>& previous = *stamp;
    if (previous.has_value()) {
        std::int64_t at = 0;
        const std::string& text = *previous;
        const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), at);
        if (ec == std::errc{} && now - from_ms(at) < kEvery) {
            return false;
        }
    }
    return kv::replace_if(*db_, kStampKey, previous, std::to_string(to_ms(now)));
}

std::vector<JobResult> Maintenance::run() {
    using Job = Result<std::string> (Maintenance::*)();
    // Order matters: snapshots after sessions (drops what retention pruned), database last
    // (vacuums what the others freed).
    constexpr std::array<std::pair<std::string_view, Job>, 6> kJobs{{
        {"sessions", &Maintenance::sessions},
        {"snapshots", &Maintenance::snapshots},
        {"scratch", &Maintenance::scratch},
        {"logs", &Maintenance::logs},
        {"heavy", &Maintenance::heavy},
        {"database", &Maintenance::database},
    }};
    std::vector<JobResult> report;
    for (const auto& [name, job] : kJobs) {
        auto done = (this->*job)();
        report.push_back(JobResult{.job = std::string(name),
                                   .summary = done ? *done : std::string(),
                                   .error = done ? std::nullopt : std::optional(done.error())});
    }
    return report;
}

Result<std::vector<fs::path>> Maintenance::repos() {
    auto roots = sessions::repo_roots(*db_);
    if (!roots) {
        return std::unexpected(roots.error());
    }
    std::vector<fs::path> out;
    for (const std::string& root : *roots) {
        if (exists(root)) {
            out.emplace_back(root);
        }
    }
    return out;
}

Result<std::string> Maintenance::sessions() {
    auto scopes = sessions::scopes(*db_);
    if (!scopes) {
        return std::unexpected(scopes.error());
    }
    std::size_t pruned = 0;
    std::size_t gone = 0;
    for (const std::string& scope : *scopes) {
        // Claimed like a new session's retention: a session open in a window survives.
        auto dropped = sessions::prune(*db_, scope, kSessionsKept, paths_.locks());
        if (!dropped) {
            return std::unexpected(dropped.error());
        }
        pruned += dropped->size();
        if (!known_absent(scope)) {
            continue;
        }
        // The repo (or the cwd outside a repo) no longer exists: nothing can resume there.
        auto left = sessions::latest(*db_, scope);
        if (!left) {
            return std::unexpected(left.error());
        }
        for (const Session& s : *left) {
            auto removed = sessions::remove(*db_, s.id);
            if (!removed) {
                return std::unexpected(removed.error());
            }
            gone += removed->size();
        }
    }
    return std::format("pruned {} sessions, dropped {} of deleted dirs", pruned, gone);
}

Result<std::string> Maintenance::snapshots() {
    const fs::path root = paths_.snapshots();
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        return std::string("no snapshots");
    }
    std::vector<fs::path> dirs;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        dirs.push_back(entry.path());
    }
    if (ec) {
        return fail(Code::io, std::format("cannot list {}: {}", root.string(), ec.message()));
    }
    int dropped = 0;
    for (const fs::path& dir : dirs) {
        const auto name = dir.filename().string();
        std::int64_t id = 0;
        std::from_chars(name.data(), name.data() + name.size(), id);
        if (id <= 0 || std::to_string(id) != name) {
            continue; // not a session's: whatever the user keeps here is theirs
        }
        const auto session = sessions::get(*db_, id);
        if (session) {
            continue;
        }
        if (session.error().code != Code::not_found) {
            return std::unexpected(session.error());
        }
        const auto files = snapshot_files(dir);
        if (files.empty()) {
            continue; // holds something lol did not write
        }
        for (const fs::path& file : files) {
            fs::remove(file, ec);
            if (ec) {
                return fail(Code::io,
                            std::format("cannot remove {}: {}", file.string(), ec.message()));
            }
        }
        fs::remove(dir, ec); // stays when something was put there meanwhile
        if (!ec) {
            ++dropped;
        }
    }
    return std::format("dropped the snapshots of {} deleted sessions", dropped);
}

Result<std::string> Maintenance::scratch() {
    auto roots = repos();
    if (!roots) {
        return std::unexpected(roots.error());
    }
    std::vector<fs::path> dirs;
    for (const fs::path& repo : *roots) {
        // tmp/ may be a symlink out of the repo: sweep only a tmp/lol that really lives here.
        if (real_dir(repo / "tmp")) {
            dirs.push_back(repo / "tmp" / "lol");
        }
    }
    dirs.push_back(paths_.cache);
    const TimePoint cutoff = now_() - kScratchAge;
    int removed = 0;
    for (const fs::path& dir : dirs) {
        auto swept = sweep_old(dir, cutoff);
        if (!swept) {
            return std::unexpected(swept.error());
        }
        removed += *swept;
    }
    return std::format("removed {} scratch files", removed);
}

Result<std::string> Maintenance::logs() {
    const fs::path dir = paths_.logs();
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        return std::string("no logs");
    }
    std::vector<std::pair<TimePoint, fs::path>> files;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.is_regular_file(ec) && !entry.is_symlink(ec)) {
            files.emplace_back(modified(entry.path()).value_or(TimePoint{}), entry.path());
        }
    }
    if (ec) {
        return fail(Code::io, std::format("cannot list {}: {}", dir.string(), ec.message()));
    }
    std::ranges::sort(files, std::ranges::greater{});
    int removed = 0;
    for (std::size_t i = kLogsKept; i < files.size(); ++i) {
        if (!fs::remove(files[i].second, ec) || ec) {
            return fail(
                Code::io,
                std::format("cannot remove {}: {}", files[i].second.string(), ec.message()));
        }
        ++removed;
    }
    return std::format("removed {} old logs", removed);
}

Result<std::string> Maintenance::heavy() {
    auto swept = heavy::sweep(*db_);
    if (!swept) {
        return std::unexpected(swept.error());
    }
    return std::format("freed {} dead heavy rows", *swept);
}

Result<std::string> Maintenance::database() {
    auto stats = detail::guard([&] {
        db_->raw().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        db_->raw().exec("PRAGMA optimize");
        const auto free_pages = db_->raw().execAndGet("PRAGMA freelist_count").getInt64();
        const auto pages = db_->raw().execAndGet("PRAGMA page_count").getInt64();
        const bool vacuum = pages > 0 && free_pages * 4 > pages;
        if (vacuum) {
            db_->raw().exec("VACUUM");
        }
        return std::format("checkpointed, optimized{}", vacuum ? ", vacuumed" : "");
    });
    return stats;
}

} // namespace lol::store
