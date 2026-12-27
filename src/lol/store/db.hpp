#pragma once

#include "lol/store/error.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>
#include <utility>

namespace SQLite { // NOLINT(readability-identifier-naming): SQLiteCpp's namespace
class Database;
class Statement;
} // namespace SQLite

namespace lol::store {

// A cached prepared statement in use. Resets it on scope exit, so a half-read SELECT never keeps
// the connection's read snapshot (and the WAL) pinned until the statement's next use.
class Stmt {
public:
    explicit Stmt(SQLite::Statement& statement) : statement_(&statement) {}

    Stmt(Stmt&& other) noexcept : statement_(std::exchange(other.statement_, nullptr)) {}

    Stmt& operator=(Stmt&&) = delete;
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    ~Stmt();

    SQLite::Statement* operator->() const { return statement_; }

    SQLite::Statement& operator*() const { return *statement_; }

private:
    SQLite::Statement* statement_;
};

// One connection to lol.db. Opening applies the pragmas of docs/idea/16-systems-tricks.md § SQLite
// and runs forward-only migrations keyed by PRAGMA user_version. A Db is used by one thread at a
// time; other threads and processes open their own (WAL lets them read while one writes).
class Db {
public:
    // How long a statement (and open() itself) waits for another process's lock before it is
    // Code::busy.
    static constexpr std::chrono::milliseconds kBusyWait{5000};

    // `busy_wait`: a test of what comes after the wait passes less.
    [[nodiscard]] static Result<Db> open(const std::filesystem::path& path,
                                         std::chrono::milliseconds busy_wait = kBusyWait);

    // For a look at a lol.db that may be in any state: changes nothing (no migration, no new file),
    // works on a full disk, and waits at most `wait` for another process. Reads only.
    [[nodiscard]] static Result<Db> open_to_read(const std::filesystem::path& path,
                                                 std::chrono::milliseconds wait);

    Db(Db&& other) noexcept;
    Db& operator=(Db&& other) noexcept;
    Db(const Db&) = delete;
    Db& operator=(const Db&) = delete;
    ~Db(); // writes nothing: an exit never waits for another lol's lock

    [[nodiscard]] Result<void> exec(std::string_view sql);

    [[nodiscard]] Result<int> user_version();

    // Whether open() would still take this lol.db: Code::newer_schema, as open() says it, once a
    // newer lol has migrated it. This connection goes on with it either way.
    [[nodiscard]] Result<void> opens_again();

    [[nodiscard]] const std::filesystem::path& path() const;

    // Store internals: the cached prepared statement for `sql`, bindings cleared. Throws
    // SQLite::Exception; call it only inside guard() (lol/store/sql.hpp). Not reentrant per SQL.
    [[nodiscard]] Stmt stmt(std::string_view sql);

    [[nodiscard]] SQLite::Database& raw();

private:
    friend class Txn;
    struct Impl;
    explicit Db(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// A write transaction owned by a scope: BEGIN IMMEDIATE on begin(), ROLLBACK in the destructor
// unless commit() ran. Inside an open transaction (a Writer batch, a caller's Txn) it nests as a
// SAVEPOINT, so store functions compose without knowing who called them.
class Txn {
public:
    [[nodiscard]] static Result<Txn> begin(Db& db);

    Txn(Txn&& other) noexcept;
    Txn& operator=(Txn&&) = delete;
    Txn(const Txn&) = delete;
    Txn& operator=(const Txn&) = delete;
    ~Txn();

    [[nodiscard]] Result<void> commit();

private:
    Txn(Db& db, std::string savepoint);
    Db* db_;
    std::string savepoint_; // empty = top-level BEGIN IMMEDIATE
};

// The schema version this binary writes. Opening a DB with a higher user_version fails.
[[nodiscard]] int schema_version();

} // namespace lol::store
