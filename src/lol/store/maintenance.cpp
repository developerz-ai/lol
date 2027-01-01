#include "lol/store/maintenance.hpp"

#include "lol/config/project.hpp"
#include "lol/config/scratchpad.hpp"
#include "lol/store/heavy.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/sql.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::store {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kStampKey = "maintenance_at";

constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

// When `path` was last written or put there, the later one: what an archive is unpacked to has the
// times it was packed with, years ago. A symlink is not followed: a link in scratch is judged (and
// removed) itself.
std::optional<TimePoint> touched(const fs::path& path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        return std::nullopt;
    }
    return TimePoint{std::chrono::seconds{std::max(st.st_mtim.tv_sec, st.st_ctim.tv_sec)}};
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

// Adds each path that begins with `dir` in `text`, a message as JSON, with `in` put in front of it:
// the dir as written, then up to the end of the line or of the text. A name may hold any other
// character, a blank or a quote too, and each of them ends one as often (`cat a.md|head`,
// `build:debug.log`, a sentence's dot). Nobody can tell, so each reading is added: one too many
// only keeps a file.
void paths_named(std::string_view text,
                 std::string_view dir,
                 std::string_view in,
                 std::set<std::string, std::less<>>& out) {
    constexpr std::size_t kLongest = 4096; // of a path
    // Of one place. What is in quotes is whole at their end, so that one is added after these, too.
    constexpr int kReadings = 24;
    const auto add = [&out](const std::string& path) {
        out.insert(path);
        if (path.ends_with('.')) {
            out.insert(path.substr(0, path.size() - 1));
        }
    };
    for (auto at = text.find(dir); at != std::string_view::npos; at = text.find(dir, at + 1)) {
        const auto line = text.substr(at, kLongest);
        auto path =
            std::format("{}{}", in, dir); // a backslash is the shell's own, in front of a blank
        auto as_it_stands = path;         // or a letter of the name
        int readings = 0;
        for (auto i = dir.size(); i < line.size() && line[i] != '"'; ++i) {
            auto c = line[i];
            if (c == '\\') { // JSON's: of a backslash or a `"`, else of the end of the line
                c = line.substr(i + 1, 1).find_first_of("\\\"") == 0 ? line[++i] : '\n';
            }
            if (c == '\n') {
                break;
            }
            const bool blank = c == '\\' && line.substr(i + 1, 1) == " ";
            const bool quote = c == '\'' || c == '`' || c == '"';
            if (quote || (!blank && readings < kReadings &&
                          std::string_view(" <>()[]{},;:|&\\").contains(c))) {
                add(path);
                add(as_it_stands);
                if (++readings > kReadings) {
                    break;
                }
            }
            as_it_stands += c;
            if (c != '\\') {
                path += c;
            } else if (blank) {
                as_it_stands += ' ';
                path += ' ';
                ++i;
            }
        }
        add(path);
        add(as_it_stands);
    }
}

// Is the directory `path` on `mount`? A bind mount is another one on the same device.
bool on_mount(const fs::path& path, const config::MountId& mount) {
    const config::Fd dir{::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    return dir && config::same_mount(config::mount_id(dir.get()), mount);
}

struct Swept {
    int removed = 0;
    int left = 0;      // files that could not be removed
    std::string why{}; // of the first of them
};

// Deletes entries older than `cutoff` under `root`, except `exempt` files, then the empty dirs that
// are as old or that this emptied: a fresh one is a running lol's, which writes into it next. Never
// follows a directory symlink nor enters a mount, so nothing outside `root` is reachable. A file
// that cannot go (a container's, written as root) stops nothing. A stop request ends the walk
// before anything is deleted.
Result<void> sweep_old(const fs::path& root,
                       TimePoint cutoff,
                       const std::set<std::string, std::less<>>& exempt,
                       const std::stop_token& stop,
                       Swept& swept) {
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(root, ec))) {
        return {};
    }
    const config::Fd top{::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    const auto mount = top ? config::mount_id(top.get()) : config::MountId{};

    struct Dir {
        fs::path path;
        bool old = false;
    };

    std::vector<fs::path> files;
    std::vector<Dir> dirs;
    std::set<fs::path> emptied; // something in it went
    // An unreadable directory below (EACCES) is skipped: one of them must not stop the cleaning of
    // everything else for good.
    for (fs::recursive_directory_iterator
             it(root, fs::directory_options::skip_permission_denied, ec),
         end;
         !ec && it != end;
         it.increment(ec)) {
        if (stop.stop_requested()) {
            return fail(Code::interrupted, std::format("stopped walking {}", root.string()));
        }
        const auto type = it->symlink_status(ec).type();
        if (type == fs::file_type::directory) {
            if (it->path().filename() == "kept") {
                it.disable_recursion_pending(); // the user's files, moved there instead of deleted
                continue;
            }
            if (!on_mount(it->path(), mount)) {
                it.disable_recursion_pending(); // mounted here from elsewhere: not lol's scratch
                continue;
            }
            const auto at = touched(it->path());
            dirs.push_back({.path = it->path(), .old = at && *at < cutoff});
        } else if (const auto at = touched(it->path());
                   at && *at < cutoff && !exempt.contains(it->path().string())) {
            files.push_back(it->path());
        }
    }
    if (ec) {
        return fail(Code::io, std::format("cannot walk {}: {}", root.string(), ec.message()));
    }
    for (const fs::path& file : files) {
        fs::remove(file, ec); // gone since the walk is as good
        if (!ec) {
            ++swept.removed;
            emptied.insert(file.parent_path());
        } else if (swept.left++ == 0) {
            swept.why = std::format("cannot remove {}: {}", file.string(), ec.message());
        }
    }
    // Deepest first, so a dir emptied by its children's removal goes too.
    std::ranges::sort(dirs, std::ranges::greater{}, [](const Dir& d) {
        return std::ranges::distance(d.path.begin(), d.path.end());
    });
    for (const Dir& dir : dirs) {
        if ((dir.old || emptied.contains(dir.path)) && fs::is_empty(dir.path, ec) && !ec &&
            fs::remove(dir.path, ec)) {
            emptied.insert(dir.path.parent_path());
        }
        ec.clear();
    }
    return {};
}

// SQLite's temporary storage on disk while it lives, back in RAM after (a VACUUM that is
// interrupted included).
class TempOnDisk {
public:
    explicit TempOnDisk(SQLite::Database& db) : db_(&db) { db_->exec("PRAGMA temp_store = FILE"); }

    TempOnDisk(const TempOnDisk&) = delete;
    TempOnDisk& operator=(const TempOnDisk&) = delete;
    TempOnDisk(TempOnDisk&&) = delete;
    TempOnDisk& operator=(TempOnDisk&&) = delete;

    // tryExec: a destructor reports nothing, and a connection that cannot set it is closing.
    ~TempOnDisk() { static_cast<void>(db_->tryExec("PRAGMA temp_store = MEMORY")); }

private:
    SQLite::Database* db_;
};

// While it lives, the SQL on `db` stops with SQLITE_INTERRUPT within kSteps VM instructions of a
// stop request.
class Interruptible {
public:
    // `stop` outlives this object.
    Interruptible(sqlite3* db, std::stop_token& stop) : db_(db) {
        sqlite3_progress_handler(db_, kSteps, &stopped, &stop);
    }

    Interruptible(const Interruptible&) = delete;
    Interruptible& operator=(const Interruptible&) = delete;
    Interruptible(Interruptible&&) = delete;
    Interruptible& operator=(Interruptible&&) = delete;

    ~Interruptible() { sqlite3_progress_handler(db_, 0, nullptr, nullptr); }

private:
    static constexpr int kSteps = 16;

    static int stopped(void* stop) {
        return static_cast<const std::stop_token*>(stop)->stop_requested() ? 1 : 0;
    }

    sqlite3* db_;
};

} // namespace

Maintenance::Maintenance(Db& db, Paths paths, Now now, std::int64_t vacuum_from)
    : db_(&db), paths_(std::move(paths)), now_(std::move(now)), vacuum_from_(vacuum_from) {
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
        const auto since = now - from_ms(at);
        if (ec == std::errc{} && since >= decltype(since)::zero() && since < kEvery) {
            return false;
        }
    }
    auto stamped = std::to_string(to_ms(now));
    auto won = kv::replace_if(*db_, kStampKey, previous, stamped);
    if (won && *won) {
        claimed_ = Claim{.previous = previous.value_or("0"), .stamped = std::move(stamped)};
    }
    return won;
}

Result<bool> Maintenance::unclaim() {
    const auto claim = std::exchange(claimed_, std::nullopt);
    if (!claim) {
        return false;
    }
    return kv::replace_if(*db_, kStampKey, claim->stamped, claim->previous);
}

std::vector<JobResult> Maintenance::run(const std::stop_token& stop, const Quietly& quietly) {
    struct Job {
        std::string_view name;
        Result<std::string> (Maintenance::*run)();
        bool walks = false; // reads lol.db at most
    };

    // The database last: it vacuums what the others freed.
    constexpr std::array<Job, 5> kJobs{{
        {.name = "sessions", .run = &Maintenance::sessions},
        {.name = "scratch", .run = &Maintenance::scratch, .walks = true},
        {.name = "scratchpads", .run = &Maintenance::scratchpads, .walks = true},
        {.name = "heavy", .run = &Maintenance::heavy},
        {.name = "database", .run = &Maintenance::database},
    }};
    std::vector<JobResult> report;
    stop_ = stop; // for the walks and the statements of the jobs
    // From any thread, at once: SQLite ends the statement in flight with SQLITE_INTERRUPT.
    sqlite3* const handle = db_->raw().getHandle();
    const std::stop_callback interrupt(stop, [handle] { sqlite3_interrupt(handle); });
    // An interrupt that lands between two statements is lost: the next one (a VACUUM) would run to
    // its end. The progress handler sees the token at that statement's start, and every few steps.
    const Interruptible checked(handle, stop_);
    for (const auto& [name, job, walks] : kJobs) {
        if (stop.stop_requested()) {
            break;
        }
        // A job done in the last 24 h is not run again: lols that only run `lol -p` exit before
        // the day's run ends, and each one gets further than the last.
        const auto key = std::format("{}.{}", kStampKey, name);
        if (done_since(key, now_() - kEvery)) {
            continue;
        }
        Result<std::string> done;
        const auto work = [&] { done = (this->*job)(); };
        if (walks && quietly) {
            quietly(work);
        } else {
            work();
        }
        if (done) {
            // Not stamped: the job runs again next time, and the report says why.
            if (auto stamped = kv::set(*db_, key, std::to_string(to_ms(now_()))); !stamped) {
                done = std::unexpected(stamped.error());
            }
        }
        report.push_back(JobResult{.job = std::string(name),
                                   .summary = done ? *done : std::string(),
                                   .error = done ? std::nullopt : std::optional(done.error())});
    }
    return report;
}

bool Maintenance::done_since(const std::string& key, TimePoint since) {
    const auto stamp = kv::get(*db_, key);
    const std::string text = stamp ? stamp->value_or(std::string{}) : std::string{};
    if (text.empty()) {
        return false;
    }
    std::int64_t at = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), at);
    // A stamp from the future (a clock that was once ahead) counts as never.
    return ec == std::errc{} && from_ms(at) >= since && from_ms(at) <= now_();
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
        auto dropped = sessions::prune(*db_, scope, now_(), kSessionsKept, paths_.locks());
        if (!dropped) {
            return std::unexpected(dropped.error());
        }
        pruned += dropped->size();
        // The repo (or the cwd outside a repo) no longer exists: nothing can resume there. Unless
        // its parent is gone too (a disk not mounted, a moved home), or it may come back (moved,
        // restored): its sessions go once none was used for 7 days.
        if (!known_absent(scope) || !exists(fs::path{scope}.parent_path().string())) {
            continue;
        }
        auto left = sessions::latest(*db_, scope);
        if (!left) {
            return std::unexpected(left.error());
        }
        for (const Session& s : *left) {
            if (now_() - s.updated_at < kGoneKept) {
                continue;
            }
            const auto claim = SessionLock::acquire(paths_.locks(), s.id);
            if (!claim) {
                continue; // open in a window (or a doubt): the work in it goes on
            }
            auto removed = sessions::remove(*db_, s.id);
            if (!removed) {
                return std::unexpected(removed.error());
            }
            gone += removed->size();
        }
    }
    return std::format("pruned {} sessions, dropped {} of deleted dirs", pruned, gone);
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
    const auto keep = referenced(dirs);
    if (!keep) {
        return std::unexpected(keep.error());
    }
    const TimePoint cutoff = now_() - kScratchAge;
    Swept swept;
    for (const fs::path& dir : dirs) {
        if (auto done = sweep_old(dir, cutoff, *keep, stop_, swept); !done) {
            return std::unexpected(done.error());
        }
    }
    auto report = std::format("removed {} scratch files", swept.removed);
    if (swept.left > 0) {
        report += std::format("; {} left ({})", swept.left, swept.why);
    }
    return report;
}

Result<std::string> Maintenance::scratchpads() {
    const fs::path& root = paths_.scratchpads;
    // Never through a symlink nor into another user's directory: every step below is through it.
    const config::Fd pads = config::open_scratchpads(root);
    if (!pads) {
        return std::string("removed 0 scratchpads");
    }
    const TimePoint cutoff = now_() - kScratchpadAge;
    // `<hash of ~/.lol>-<session>-XXXXXX`: another home's (a test's, a HOME=… run) is not this
    // one's. Every open makes a new one, so a pad is only ever used by the lol that made it: a
    // resume of its session never shares it.
    const auto home = config::path_hash(paths_.lol_dir()) + "-";
    int removed = 0;
    std::string stayed; // what could not go, by pad: never silent
    // Not in a signal: the walk's room is on the heap, so it goes deep on a thread's small stack.
    std::vector<config::DirLevel> walk(config::kSweepDepth);

    struct Close {
        void operator()(DIR* d) const { ::closedir(d); }
    };

    // Names alone, through `pads`: a /tmp may hold thousands of other homes' (tests make one each),
    // and a path built and taken apart for each was most of this job.
    config::Fd again{::openat(pads.get(), ".", kDirFlags)};
    const std::unique_ptr<DIR, Close> names(again ? ::fdopendir(again.get()) : nullptr);
    const auto cannot_walk = [&root] {
        const std::error_code why(errno, std::generic_category());
        return fail(Code::io, std::format("cannot walk {}: {}", root.string(), why.message()));
    };
    if (!names) {
        return cannot_walk();
    }
    (void)again.release(); // closedir's now
    for (;;) {
        if (stop_.stop_requested()) {
            return fail(Code::interrupted, std::format("stopped walking {}", root.string()));
        }
        errno = 0;
        const auto* entry = ::readdir(names.get()); // NOLINT(concurrency-mt-unsafe): its own DIR
        if (entry == nullptr) {
            if (errno != 0) {
                return cannot_walk();
            }
            break;
        }
        const std::string_view found{&entry->d_name[0]};
        if (!found.starts_with(home)) {
            continue; // not one of this home's
        }
        const std::string name{found};
        std::int64_t id = 0;
        const char* const stop = name.data() + name.size();
        const auto [last, bad] = std::from_chars(name.data() + home.size(), stop, id);
        if (bad != std::errc{} || last == stop || *last != '-') {
            continue;
        }
        struct stat st{};
        // A session open in a lol keeps its scratchpad, however old.
        if (::fstatat(pads.get(), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISDIR(st.st_mode) || TimePoint{std::chrono::seconds{st.st_mtim.tv_sec}} >= cutoff ||
            SessionLock::held(paths_.locks(), id)) {
            continue;
        }
        const config::Fd dir{::openat(pads.get(), name.c_str(), kDirFlags)};
        if (!dir) {
            continue;
        }
        if (const auto left = config::remove_dir(pads.get(), name.c_str(), dir.get(), walk);
            left > 0) {
            stayed += std::format("; scratchpad {}: {} entries left", name, left);
        } else {
            ++removed;
        }
    }
    return std::format("removed {} scratchpads{}", removed, stayed);
}

Result<std::set<std::string, std::less<>>>
Maintenance::referenced(const std::vector<fs::path>& dirs) {
    std::vector<std::string> roots;
    for (const fs::path& dir : dirs) {
        roots.push_back(dir.string() + "/");
    }
    // Its subagents' messages count with it.
    auto live = sessions::held(*db_, paths_.locks());
    if (!live) {
        return std::unexpected(live.error());
    }
    return detail::guard([&] {
        std::set<std::string, std::less<>> named;
        auto q = db_->stmt("WITH RECURSIVE tree(id) AS (SELECT ?1"
                           " UNION SELECT s.id FROM sessions s JOIN tree ON s.parent_id = tree.id)"
                           " SELECT content_json FROM messages WHERE session_id IN tree");
        for (const Session& session : *live) {
            q->reset();
            q->bind(1, session.id);
            const auto own = session.repo_root.empty() ? std::string{} : session.repo_root + "/";
            while (q->executeStep()) {
                const std::string_view text = q->getColumn(0).getText();
                for (const auto& root : roots) {
                    paths_named(text, root, {}, named);
                }
                if (!own.empty()) { // as the model writes them: `cat tmp/lol/notes.md`
                    paths_named(text, "tmp/lol/", own, named);
                }
            }
        }
        return named;
    });
}

bool Maintenance::another_lol_live() {
    auto live = sessions::held(*db_, paths_.locks());
    if (!live) {
        return true; // a doubt never takes the write lock for long
    }
    return std::ranges::any_of(
        *live, [&](const Session& s) { return !SessionLock::held_by_me(paths_.locks(), s.id); });
}

Result<std::string> Maintenance::heavy() {
    auto swept = heavy::sweep(*db_);
    if (!swept) {
        return std::unexpected(swept.error());
    }
    return std::format("freed {} dead heavy rows", *swept);
}

Result<std::string> Maintenance::database() {
    const auto stopped = [] {
        return fail(Code::interrupted, "stopped before the next statement");
    };
    auto stats = detail::guard([&]() -> Result<std::string> {
        auto& db = db_->raw();
        db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
        if (stop_.stop_requested()) {
            return stopped();
        }
        // The statistics an older lol took. No plan is better with them, and those of a young
        // lol.db, where one session has most rows, make SQLite read whole tables.
        db.exec("DROP TABLE IF EXISTS sqlite_stat1");
        const auto free_pages = db.execAndGet("PRAGMA freelist_count").getInt64();
        const auto pages = db.execAndGet("PRAGMA page_count").getInt64();
        const auto page_size = db.execAndGet("PRAGMA page_size").getInt64();
        if (pages == 0 || free_pages * 4 <= pages || pages * page_size < vacuum_from_) {
            return std::string{"checkpointed"};
        }
        // A VACUUM holds the write lock for as long as it rewrites (seconds at 1 GB): another lol
        // would wait on every save. Tomorrow's run tries again.
        if (another_lol_live()) {
            return std::string{"checkpointed (no VACUUM: another lol is live)"};
        }
        if (stop_.stop_requested()) {
            return stopped();
        }
        // Its temporary copy on disk, not in RAM (a 1 GB lol.db took 900 MB of it), and the WAL
        // it wrote truncated after.
        {
            const TempOnDisk on_disk(db);
            db.exec("VACUUM");
        }
        db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
        return std::string{"checkpointed, vacuumed"};
    });
    return stats;
}

} // namespace lol::store
