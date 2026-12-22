#include "lol/store/db.hpp"

#include "lol/config/private_dir.hpp"
#include "lol/store/schema.hpp"
#include "lol/store/sql.hpp"

#include <sqlite3.h>

#include <SQLiteCpp/Transaction.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <functional>
#include <string>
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

// The path as one shell word.
std::string quoted(const fs::path& path) {
    std::string out = "'";
    for (const char c : path.string()) {
        out += c == '\'' ? std::string{"'\\''"} : std::string(1, c);
    }
    return out + "'";
}

// An error of opening `path`: the message names the file, the fix is for that file.
Error about(const fs::path& path, Error error) {
    if (!error.message.contains(path.string())) {
        error.message = std::format("{}: {}", path.string(), error.message);
    }
    if (error.code == Code::corrupt) {
        error.message += "; moved aside, lol starts a fresh one";
        // Quoted, then the glob outside the quotes: the file and its -wal, -shm.
        error.fix = broken_fix(
            quoted(path),
            quoted(path.parent_path() / ("broken-" + path.filename().string() + ".XXXXXX")));
    }
    return error;
}

} // namespace

namespace detail {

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
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB:
        return Error{.code = Code::corrupt,
                     .message = std::format("lol.db is damaged: {}", e.what()),
                     .fix = broken_fix("~/.lol/lol.db", "~/.lol/broken-lol.db.XXXXXX")};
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
                                      "PRAGMA cache_size = -8000;"
                                      // PRAGMA optimize (every close) samples 400 rows a
                                      // table instead of reading all: a close of a big lol.db
                                      // never holds an exit.
                                      "PRAGMA analysis_limit = 400;";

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
            return fail(
                Code::newer_schema,
                std::format(
                    "{} has schema v{}, this lol knows up to v{}", path.string(), version, latest),
                "lol update");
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

    fs::path path;
    SQLite::Database db;
    std::unordered_map<std::string, std::unique_ptr<SQLite::Statement>, StringHash, std::equal_to<>>
        statements;
    int savepoints = 0;
};

Db::Db(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {
}

Db::Db(Db&& other) noexcept = default;

Db& Db::operator=(Db&& other) noexcept = default;

Db::~Db() {
    if (impl_) {
        impl_->statements.clear();
        // Best effort by design: a failed optimize only costs query-plan quality, and a
        // destructor has nowhere to report it. tryExec returns the code instead of throwing.
        static_cast<void>(impl_->db.tryExec("PRAGMA optimize"));
    }
}

Result<Db> Db::open(const fs::path& path, std::chrono::milliseconds busy_wait) {
    const auto dir = path.parent_path();
    if (const auto ec = config::create_private_dir(dir)) {
        return fail(Code::io, std::format("cannot create {}: {}", dir.string(), ec.message()));
    }
    auto attempt = [&] {
        return detail::guard([&]() -> Result<Db> {
            auto impl = std::make_unique<Impl>(path, busy_wait);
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
            raw.exec("BEGIN IMMEDIATE");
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
    } else {
        static_cast<void>(raw.tryExec(std::format("ROLLBACK TO {0}; RELEASE {0}", savepoint_)));
    }
}

} // namespace lol::store
