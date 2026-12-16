#include "lol/store/maintenance.hpp"

#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/sql.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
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
            if (it->path().filename() == "kept") {
                it.disable_recursion_pending(); // the user's files, moved there instead of deleted
                continue;
            }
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

// Exactly what undo writes (FileSnapshots::save, contracts § 12): these keys with these types, and
// no other. Anything else is someone else's file.
bool is_undo_record(const boost::json::object& o) {
    const auto* agent = o.if_contains("agent");
    const auto* step = o.if_contains("step");
    const auto* path = o.if_contains("path");
    if (agent == nullptr || !agent->is_string() || step == nullptr || !step->is_string() ||
        path == nullptr || !path->is_string() || !path->get_string().starts_with('/')) {
        return false;
    }
    return std::ranges::all_of(o, [](const auto& member) {
        const auto key = member.key();
        const auto& value = member.value();
        return key == "agent" || key == "step" || key == "path" ||
               (key == "mode" && value.is_int64()) || (key == "after" && value.is_string()) ||
               (key == "bash" && value.is_bool());
    });
}

// What one of undo's records names in its directory: itself, and the copy of the old bytes when
// the file existed. nullopt = not a record of undo's, or unreadable.
std::optional<std::vector<fs::path>> named_by(const fs::path& record) {
    constexpr std::size_t kLargest = std::size_t{64} << 10U; // a path and a few short fields
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(record, ec))) {
        return std::nullopt;
    }
    std::ifstream in(record, std::ios::binary);
    std::string text(kLargest + 1, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(in.gcount()));
    if (text.size() > kLargest) {
        return std::nullopt;
    }
    const auto json = boost::json::parse(text, ec);
    const auto* o = ec ? nullptr : json.if_object();
    if (o == nullptr || !is_undo_record(*o)) {
        return std::nullopt;
    }
    std::vector<fs::path> names;
    if (o->contains("mode")) { // last, so that a copy never outlives what names it
        names.push_back(fs::path(record).replace_extension());
    }
    names.push_back(record);
    return names;
}

} // namespace

Result<bool> remove_snapshots(const fs::path& dir) {
    if (!real_dir(dir)) {
        return false;
    }
    std::vector<fs::path> ours;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const auto number = entry.path().stem().string();
        if (entry.path().extension() != ".json" || number.empty() ||
            !std::ranges::all_of(number, [](char c) { return c >= '0' && c <= '9'; })) {
            continue;
        }
        const auto names = named_by(entry.path());
        if (!names) {
            return false; // nobody knows what it stands for
        }
        ours.insert(ours.end(), names->begin(), names->end());
    }
    if (ec) {
        return fail(Code::io, std::format("cannot list {}: {}", dir.string(), ec.message()));
    }
    // One by one and by name, so that nothing else can go: unlink takes no directory and follows
    // no link, and rmdir takes only an empty one.
    for (const fs::path& file : ours) {
        if (!fs::is_regular_file(fs::symlink_status(file, ec))) {
            continue; // gone, or something the user put there
        }
        if (::unlink(file.c_str()) != 0 && errno != ENOENT) {
            return fail(Code::io,
                        std::format("cannot remove {}: {}",
                                    file.string(),
                                    std::generic_category().message(errno)));
        }
    }
    return !ours.empty() && ::rmdir(dir.c_str()) == 0;
}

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
    constexpr std::array<std::pair<std::string_view, Job>, 5> kJobs{{
        {"sessions", &Maintenance::sessions},
        {"snapshots", &Maintenance::snapshots},
        {"scratch", &Maintenance::scratch},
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
        const auto removed = remove_snapshots(dir);
        if (!removed) {
            return std::unexpected(removed.error());
        }
        dropped += *removed ? 1 : 0;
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
