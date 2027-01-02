#include "lol/store/db.hpp"

#include "lol/config/private_dir.hpp"
#include "lol/os/fd.hpp"
#include "lol/store/schema.hpp"
#include "lol/store/sql.hpp"

#include <fcntl.h>
#include <sqlite3.h>
#include <unistd.h>

#include <SQLiteCpp/Transaction.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <format>
#include <functional>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>

namespace lol::store {

namespace fs = std::filesystem;

namespace {

// Moves the database with its -wal and -shm aside (the database alone, moved, would meet its old
// WAL again) into a directory made fresh from the `aside` template, a name the glob does not
// match: a second recovery never overwrites the first one's copy, and nothing moves when the
// directory cannot be made. Both are shell words; the fix is the command alone, so that it runs
// as pasted.
std::string broken_fix(std::string_view db, std::string_view aside) {
    return std::format("lol_aside=$(mktemp -d {1}) && mv {0}* \"$lol_aside\"/", db, aside);
}

// `dir` is a shell word.
std::string full_fix(std::string_view dir) {
    return std::format("free some space there: df -h {}", dir);
}

// The path as one shell word.
std::string quoted(const fs::path& path) {
    std::string out = "'";
    for (const char c : path.string()) {
        out += c == '\'' ? std::string{"'\\''"} : std::string(1, c);
    }
    return out + "'";
}

// Asks the system what SQLite does not say: "unable to open database file" and "disk I/O error"
// stand for any reason, and a file system without locks for another lol at work. In a file beside
// `path`, never in it: to close that one would drop the locks that this process has on it. 0: all
// of it works now.
detail::Refused refused_beside(const fs::path& path) {
    for (const auto* part : {"", "-wal", "-shm"}) {
        if (::access((path.string() + part).c_str(), R_OK | W_OK) != 0 && errno != ENOENT) {
            return {.error = errno};
        }
    }
    std::string name = path.string() + ".probe-XXXXXX";
    const os::Fd file{::mkostemp(name.data(), O_CLOEXEC)};
    if (!file) {
        return {.error = errno};
    }
    (void)::unlink(name.c_str());
    constexpr std::array<char, std::size_t{64} * 1024> kAsMuch{}; // more than an empty lol.db takes
    for (std::size_t written = 0; written < kAsMuch.size();) {
        const auto n = ::write(file.get(), &kAsMuch.at(written), kAsMuch.size() - written);
        if (n <= 0) {
            return {.error = n < 0 ? errno : ENOSPC};
        }
        written += static_cast<std::size_t>(n);
    }
    struct flock lock{};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    if (::fcntl(file.get(), F_SETLK, &lock) != 0) {
        return {.error = errno, .locks = true};
    }
    return {};
}

// An error of opening `path`: the message names the file, the fix is for that file.
Error about(const fs::path& path, Error error) {
    if (error.code == Code::sqlite || error.code == Code::busy) {
        if (const auto refused = refused_beside(path); refused.error != 0) {
            return detail::cannot_open(path, refused);
        }
    }
    if (!error.message.contains(path.string())) {
        error.message = std::format("{}: {}", path.string(), error.message);
    }
    if (error.code == Code::corrupt) {
        error.message += "; the line below moves it aside, and lol starts a fresh one";
        // Quoted, then the glob outside the quotes: the file and its -wal, -shm.
        error.fix = broken_fix(
            quoted(path),
            quoted(path.parent_path() / ("broken-" + path.filename().string() + ".XXXXXX")));
    } else if (error.code == Code::full) {
        error.fix = full_fix(quoted(path.parent_path()));
    }
    return error;
}

} // namespace

namespace detail {

Error cannot_open(const fs::path& path, Refused refused) {
    const auto why = std::error_code(refused.error, std::generic_category()).message();
    const auto dir = quoted(path.parent_path());
    if (refused.locks) {
        return Error{.code = Code::io,
                     .message = std::format("{} cannot be used: its file system has no file locks, "
                                            "and two lols would damage it ({})",
                                            path.string(),
                                            why),
                     .fix = std::format("keep it on a local disk: mv {0} /a/local/disk/lol && "
                                        "ln -s /a/local/disk/lol {0}",
                                        dir)};
    }
    Error out{.code = Code::io,
              .message = std::format("{} cannot be written: {}", path.string(), why),
              .fix = {}};
    switch (refused.error) {
    case ENOSPC:
    case EDQUOT:
        out.code = Code::full;
        out.fix = full_fix(dir);
        break;
    case EMFILE:
    case ENFILE:
        out.fix = "raise the limit of open files: ulimit -n 4096";
        break;
    case EACCES:
    case EPERM:
        out.fix = std::format("sudo chown -R \"$(id -u)\" {0} && chmod -R u+rwX {0}", dir);
        break;
    case EROFS:
        out.fix = std::format("HOME must be a directory you can write: export HOME=/path/to/one "
                              "(now: {})",
                              path.parent_path().parent_path().string());
        break;
    default:
        break;
    }
    return out;
}

Error from_sqlite(const SQLite::Exception& e) {
    switch (e.getErrorCode()) {
    case SQLITE_BUSY:
    case SQLITE_LOCKED:
        return Error{.code = Code::busy,
                     .message = std::format("lol.db is busy: {}", e.what()),
                     .fix = "another lol is writing to it: run this again in a moment"};
    case SQLITE_INTERRUPT:
        return Error{.code = Code::interrupted,
                     .message = std::format("lol.db work stopped: {}", e.what()),
                     .fix = {}};
    case SQLITE_FULL:
        return Error{.code = Code::full, .message = e.what(), .fix = full_fix("~/.lol")};
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB:
        return Error{.code = Code::corrupt,
                     .message = std::format("lol.db is damaged: {}. If you put a backup back: a "
                                            "lol.db-wal and a lol.db-shm of the newer one were "
                                            "beside it; delete both, then put it back again",
                                            e.what()),
                     .fix = broken_fix("~/.lol/lol.db", "~/.lol/broken-lol.db.XXXXXX")};
    case SQLITE_READONLY: // most often a file that a `sudo lol` left
        return Error{.code = Code::sqlite,
                     .message = std::format("lol.db cannot be written: {}", e.what()),
                     .fix = "sudo chown -R \"$(id -u)\" ~/.lol && chmod -R u+rwX ~/.lol"};
    default:
        return Error{.code = Code::sqlite, .message = e.what(), .fix = {}};
    }
}

} // namespace detail

namespace {

struct StringHash {
    using is_transparent = void;

    std::size_t operator()(std::string_view s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
};

// docs/idea/16-systems-tricks.md § SQLite. journal_mode first: it cannot change inside a txn.
constexpr std::string_view kPragmas = "PRAGMA journal_mode = WAL;"
                                      "PRAGMA synchronous = NORMAL;"
                                      "PRAGMA foreign_keys = ON;"
                                      "PRAGMA temp_store = MEMORY;"
                                      // A checkpoint truncates the WAL back to this, so a
                                      // big write (a VACUUM) never leaves a database-sized one.
                                      "PRAGMA journal_size_limit = 67108864;"
                                      "PRAGMA mmap_size = 67108864;"
                                      "PRAGMA cache_size = -8000;";

std::unexpected<Error> newer_schema(const fs::path& path, int version) {
    return fail(Code::newer_schema,
                std::format("{} has schema v{}, this lol knows up to v{}",
                            path.string(),
                            version,
                            schema_version()),
                "lol update");
}

Result<void> migrate(SQLite::Database& db, const fs::path& path) {
    const auto steps = detail::migrations();
    const auto latest = static_cast<int>(steps.size());
    // The common case, read without the write lock: another lol's long write (a VACUUM, a big
    // save) must not keep this one from starting.
    if (db.execAndGet("PRAGMA user_version").getInt() == latest) {
        return {};
    }
    for (;;) {
        // BEGIN IMMEDIATE before reading the version: two processes opening a fresh DB at once
        // serialise here, and the second sees the first one's work.
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        const int version = db.execAndGet("PRAGMA user_version").getInt();
        if (version > latest) {
            return newer_schema(path, version);
        }
        if (version == latest) {
            txn.commit();
            return {};
        }
        try {
            steps[static_cast<std::size_t>(version)](db);
            db.exec(std::format("PRAGMA user_version = {}", version + 1));
            txn.commit();
        } catch (const SQLite::Exception& e) {
            // A disk without room for the copy keeps the table it has; a later start tries again.
            if (e.getErrorCode() == SQLITE_FULL && version >= detail::kEnough) {
                return {};
            }
            throw;
        }
    }
}

// While it lives, commits sync nothing, and none starts a checkpoint: that would copy the WAL into
// lol.db with no sync between the two.
class Unsynced {
public:
    explicit Unsynced(SQLite::Database& db) : db_(&db) {
        db.exec("PRAGMA wal_autocheckpoint = 0; PRAGMA synchronous = OFF");
    }

    Unsynced(const Unsynced&) = delete;
    Unsynced& operator=(const Unsynced&) = delete;
    Unsynced(Unsynced&&) = delete;
    Unsynced& operator=(Unsynced&&) = delete;

    ~Unsynced() {
        // Outside a transaction neither can fail: each sets a field of the connection.
        static_cast<void>(db_->tryExec("PRAGMA synchronous = NORMAL"));
        static_cast<void>(db_->tryExec("PRAGMA wal_autocheckpoint = 1000")); // SQLite's default
    }

private:
    SQLite::Database* db_;
};

} // namespace

struct Db::Impl {
    Impl(const fs::path& file, std::chrono::milliseconds wait)
        : path(file)
        , db(file.string(),
             SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE,
             static_cast<int>(wait.count())) {}

    Impl(const fs::path& file, const std::string& uri, std::chrono::milliseconds wait)
        : path(file)
        , db(uri, SQLite::OPEN_READONLY | SQLite::OPEN_URI, static_cast<int>(wait.count())) {}

    // Where SQLite keeps the WAL: lol.db may be a symlink, and it lies beside the file itself.
    [[nodiscard]] fs::path wal() const {
        return sqlite3_filename_wal(sqlite3_db_filename(db.getHandle(), "main"));
    }

    // BEGIN IMMEDIATE. The first transaction in a new WAL syncs nothing. SQLite would sync the
    // file's header and its directory there, 2 to 13 ms the first request waits for, and that
    // protects one thing: old frames a power cut could bring back under a new header. A new WAL
    // has none. What a commit promises stays the same: a kill -9 loses nothing (the kernel has
    // the pages), a power cut loses the last commits and never damages lol.db.
    void begin() {
        auto first = wal_is_new ? std::make_unique<Unsynced>(db) : nullptr;
        db.exec("BEGIN IMMEDIATE");
        std::error_code ec;
        if (first && fs::file_size(wal(), ec) != 0) {
            // Another lol wrote to it since. Asked under the write lock, so the answer holds.
            db.exec("ROLLBACK");
            first.reset();
            wal_is_new = false;
            db.exec("BEGIN IMMEDIATE");
        }
        unsynced = std::move(first);
    }

    fs::path path;
    SQLite::Database db;
    bool wal_is_new = false;            // there was none when this connection opened
    std::unique_ptr<Unsynced> unsynced; // set for the length of the first transaction
    std::unordered_map<std::string, std::unique_ptr<SQLite::Statement>, StringHash, std::equal_to<>>
        statements;
    int savepoints = 0;
};

Db::Db(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {
}

Db::Db(Db&& other) noexcept = default;

Db& Db::operator=(Db&& other) noexcept = default;

Db::~Db() = default;

Result<Db> Db::open(const fs::path& path, std::chrono::milliseconds busy_wait) {
    const auto dir = path.parent_path();
    if (const auto ec = config::create_private_dir(dir)) {
        // ~/.lol: a container's read-only HOME, or one that is no directory.
        return fail(Code::io,
                    std::format("cannot create {}: {}", dir.string(), ec.message()),
                    std::format("HOME must be a directory you can write: export HOME=/path/to/one "
                                "(now: {})",
                                dir.parent_path().string()));
    }
    auto attempt = [&] {
        return detail::guard([&]() -> Result<Db> {
            auto impl = std::make_unique<Impl>(path, busy_wait);
            std::error_code ec;
            impl->wal_is_new = !fs::exists(impl->wal(), ec) && !ec; // SQLite makes it below
            // Before its first table, or only a VACUUM can change it: then free pages go back to
            // the disk in steps (Maintenance::database). This alone without a sync, which the first
            // request would wait for: the switch to WAL below syncs the page it wrote.
            if (impl->db.execAndGet("PRAGMA page_count").getInt() == 0) {
                impl->db.exec("PRAGMA synchronous = OFF; PRAGMA auto_vacuum = INCREMENTAL;"
                              "PRAGMA synchronous = FULL");
            }
            impl->db.exec(std::string(kPragmas));
            if (auto migrated = migrate(impl->db, path); !migrated) {
                return std::unexpected(migrated.error());
            }
            return Db(std::move(impl));
        });
    };
    // Two connections switching a fresh file to WAL both hold SHARED and want EXCLUSIVE: SQLite
    // breaks that deadlock with an immediate SQLITE_BUSY that skips the busy handler. Retrying
    // the whole open, for as long as busy_timeout would have waited, settles it.
    const auto deadline = std::chrono::steady_clock::now() + busy_wait;
    auto pause = std::chrono::milliseconds(1);
    for (;;) {
        auto db = attempt();
        if (!db &&
            (db.error().code != Code::busy || std::chrono::steady_clock::now() >= deadline)) {
            return std::unexpected(about(path, std::move(db.error())));
        }
        if (db) {
            return db;
        }
        std::this_thread::sleep_for(pause);
        pause = std::min(pause * 2, std::chrono::milliseconds(50));
    }
}

Result<Db> Db::open_to_read(const fs::path& path, std::chrono::milliseconds wait) {
    std::string uri = "file:";
    for (const char c : path.string()) {
        uri += c == '?' || c == '#' || c == '%'
                   ? std::format("%{:02X}", static_cast<unsigned char>(c))
                   : std::string(1, c);
    }
    const auto attempt = [&](std::string_view mode) {
        return detail::guard([&]() -> Result<Db> {
            auto impl = std::make_unique<Impl>(path, uri + std::string{mode}, wait);
            impl->db.execAndGet(
                "SELECT count(*) FROM sqlite_master"); // opening alone reads nothing
            return Db(std::move(impl));
        });
    };
    auto db = attempt("");
    if (db || db.error().code == Code::busy || db.error().code == Code::corrupt) {
        return db;
    }
    // A WAL database wants its -shm file, which a full disk or a read-only directory refuses.
    // Without it: what the last checkpoint left.
    auto still = attempt("?immutable=1");
    return still ? std::move(still) : std::move(db);
}

Result<void> Db::exec(std::string_view sql) {
    return detail::guard([&] { impl_->db.exec(std::string(sql)); });
}

Result<int> Db::user_version() {
    return detail::guard([&] { return impl_->db.execAndGet("PRAGMA user_version").getInt(); });
}

Result<void> Db::opens_again() {
    const auto version = user_version();
    if (!version) {
        return std::unexpected(version.error());
    }
    return *version > schema_version() ? Result<void>{newer_schema(path(), *version)}
                                       : Result<void>{};
}

const fs::path& Db::path() const {
    return impl_->path;
}

Stmt::~Stmt() {
    if (statement_ != nullptr) {
        static_cast<void>(statement_->tryReset()); // a failed step already reported its error
    }
}

Stmt Db::stmt(std::string_view sql) {
    auto it = impl_->statements.find(sql);
    if (it == impl_->statements.end()) {
        it = impl_->statements
                 .emplace(std::string(sql),
                          std::make_unique<SQLite::Statement>(impl_->db, std::string(sql)))
                 .first;
    }
    SQLite::Statement& statement = *it->second;
    statement.clearBindings();
    return Stmt(statement);
}

SQLite::Database& Db::raw() {
    return impl_->db;
}

int schema_version() {
    return static_cast<int>(detail::migrations().size());
}

Txn::Txn(Db& db, std::string savepoint) : db_(&db), savepoint_(std::move(savepoint)) {
}

Txn::Txn(Txn&& other) noexcept
    : db_(std::exchange(other.db_, nullptr)), savepoint_(std::move(other.savepoint_)) {
}

Result<Txn> Txn::begin(Db& db) {
    return detail::guard([&]() -> Txn {
        SQLite::Database& raw = db.raw();
        if (sqlite3_get_autocommit(raw.getHandle()) != 0) {
            db.impl_->begin();
            return {db, {}};
        }
        std::string name = std::format("lol_sp{}", ++db.impl_->savepoints);
        raw.exec(std::format("SAVEPOINT {}", name));
        return {db, std::move(name)};
    });
}

Result<void> Txn::commit() {
    if (db_ == nullptr) {
        return fail(Code::invalid, "transaction already finished");
    }
    Db* db = std::exchange(db_, nullptr);
    auto done = detail::guard([&] {
        db->raw().exec(savepoint_.empty() ? std::string("COMMIT")
                                          : std::format("RELEASE {}", savepoint_));
    });
    if (!done) {
        // A failed COMMIT (SQLITE_BUSY on a WAL checkpoint, disk full) leaves the txn open: undo
        // it so the connection is usable and the caller sees exactly one outcome.
        db_ = db;
    } else if (savepoint_.empty()) {
        db->impl_->unsynced.reset();
        db->impl_->wal_is_new = false;
    }
    return done;
}

Txn::~Txn() {
    if (db_ == nullptr) {
        return;
    }
    // Rollback never throws here: tryExec reports by return code, and a failed rollback means
    // SQLite already rolled back (it does so itself on I/O errors).
    SQLite::Database& raw = db_->raw();
    if (savepoint_.empty()) {
        static_cast<void>(raw.tryExec("ROLLBACK"));
        db_->impl_->unsynced.reset();
    } else {
        static_cast<void>(raw.tryExec(std::format("ROLLBACK TO {0}; RELEASE {0}", savepoint_)));
    }
}

} // namespace lol::store
