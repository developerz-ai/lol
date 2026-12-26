#include "lol/store/schema.hpp"

#include <SQLiteCpp/Database.h>

#include <array>

namespace lol::store::detail {

namespace {

// v1: docs/idea/07-storage.md § lol.db schema, plus usage_daily (retention keeps /usage totals),
// messages.snapshot_tree (unused), messages.complete (a crash leaves a partial
// streamed message the resume can see), the FIFO heavy_queue and the procs registry
// (docs/idea/16-systems-tricks.md: pgids recorded so the next start reaps leftovers).
void v1(SQLite::Database& db) {
    db.exec(R"sql(
CREATE TABLE sessions (
    id            INTEGER PRIMARY KEY,
    parent_id     INTEGER REFERENCES sessions(id) ON DELETE CASCADE,
    cwd           TEXT    NOT NULL,
    repo_root     TEXT    NOT NULL DEFAULT '',
    branch        TEXT    NOT NULL DEFAULT '',
    scope         TEXT    NOT NULL,              -- retention key: repo_root, else cwd
    title         TEXT    NOT NULL DEFAULT '',
    models_json   TEXT    NOT NULL DEFAULT '[]',
    model         TEXT    NOT NULL DEFAULT '',
    created_at    INTEGER NOT NULL,
    updated_at    INTEGER NOT NULL,
    status        TEXT    NOT NULL DEFAULT 'active',
    message_count INTEGER NOT NULL DEFAULT 0,    -- counter caches, updated in the insert txn
    tokens_in     INTEGER NOT NULL DEFAULT 0,
    tokens_out    INTEGER NOT NULL DEFAULT 0,
    tokens_cached INTEGER NOT NULL DEFAULT 0,
    tokens_subs   INTEGER NOT NULL DEFAULT 0,    -- every descendant's in + out + cached
    cost_usd      REAL                           -- own + descendants; NULL = no known price
);
CREATE INDEX sessions_by_scope ON sessions(scope, updated_at) WHERE parent_id IS NULL;
CREATE INDEX sessions_by_parent ON sessions(parent_id);

CREATE TABLE messages (
    id            INTEGER PRIMARY KEY,
    session_id    INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    seq           INTEGER NOT NULL,
    role          TEXT    NOT NULL,
    content_json  TEXT    NOT NULL,
    model         TEXT    NOT NULL DEFAULT '',
    tokens_in     INTEGER NOT NULL DEFAULT 0,
    tokens_out    INTEGER NOT NULL DEFAULT 0,
    tokens_cached INTEGER NOT NULL DEFAULT 0,
    snapshot_tree TEXT,
    complete      INTEGER NOT NULL DEFAULT 1,
    created_at    INTEGER NOT NULL,
    UNIQUE (session_id, seq)
);

CREATE TABLE usage (
    id            INTEGER PRIMARY KEY,
    session_id    INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    profile       TEXT    NOT NULL,
    provider      TEXT    NOT NULL,
    model         TEXT    NOT NULL,
    tokens_in     INTEGER NOT NULL,
    tokens_out    INTEGER NOT NULL,
    tokens_cached INTEGER NOT NULL,
    cost_usd      REAL,
    at            INTEGER NOT NULL
);
CREATE INDEX usage_by_session ON usage(session_id);
CREATE INDEX usage_by_at ON usage(at);

CREATE TABLE usage_daily (
    day           TEXT    NOT NULL,
    profile       TEXT    NOT NULL,
    provider      TEXT    NOT NULL,
    model         TEXT    NOT NULL,
    tokens_in     INTEGER NOT NULL,
    tokens_out    INTEGER NOT NULL,
    tokens_cached INTEGER NOT NULL,
    cost_usd      REAL,
    PRIMARY KEY (day, profile, provider, model)
) WITHOUT ROWID;

CREATE TABLE catalog (
    profile       TEXT    NOT NULL,
    provider      TEXT    NOT NULL,
    model_id      TEXT    NOT NULL,
    context       INTEGER NOT NULL,
    price_in      REAL,                          -- USD per million tokens; NULL = unknown
    price_out     REAL,
    fetched_at    INTEGER NOT NULL,
    PRIMARY KEY (profile, provider, model_id)
) WITHOUT ROWID;

CREATE TABLE kv (
    key           TEXT PRIMARY KEY,
    value         TEXT NOT NULL
) WITHOUT ROWID;

CREATE TABLE heavy_slots (
    id            INTEGER PRIMARY KEY,
    pid           INTEGER NOT NULL,
    pid_start     INTEGER NOT NULL,
    host          TEXT    NOT NULL,
    repo          TEXT    NOT NULL,
    cmd           TEXT    NOT NULL,
    started_at    INTEGER NOT NULL
);

CREATE TABLE heavy_queue (
    id            INTEGER PRIMARY KEY AUTOINCREMENT, -- FIFO order: ids never reused
    pid           INTEGER NOT NULL,
    pid_start     INTEGER NOT NULL,
    host          TEXT    NOT NULL,
    repo          TEXT    NOT NULL,
    cmd           TEXT    NOT NULL,
    requested_at  INTEGER NOT NULL
);

CREATE TABLE procs (
    id            INTEGER PRIMARY KEY,
    owner_pid     INTEGER NOT NULL,
    owner_start   INTEGER NOT NULL,
    host          TEXT    NOT NULL,
    pgid          INTEGER NOT NULL,
    pid           INTEGER NOT NULL,
    pid_start     INTEGER NOT NULL,
    cmd           TEXT    NOT NULL,
    started_at    INTEGER NOT NULL
);
)sql");
}

// v2: the run a session has not finished (goal, done-when, gaps, todo), for /resume.
// messages.snapshot_tree stays, unused: dropping a column rewrites every message under the write
// lock, while the user waits for lol to open.
void v2(SQLite::Database& db) {
    db.exec("ALTER TABLE sessions ADD COLUMN run_json TEXT NOT NULL DEFAULT ''");
}

// v3: what a compaction rewrote away (messages::clear moves it here), so a long run's transcript
// survives its summaries. `batch` numbers the clears of a session and holds the whole history it
// cleared: the tail a compaction kept, archived before, is a row naming that one (`same_as`), so
// the next clear finds it and nothing is stored twice. Capped per session by messages::clear;
// goes with its session.
void v3(SQLite::Database& db) {
    db.exec(R"sql(
CREATE TABLE messages_archive (
    id            INTEGER PRIMARY KEY,
    session_id    INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    batch         INTEGER NOT NULL,              -- the session's clear that archived it, from 1
    seq           INTEGER NOT NULL,              -- its seq in messages when it was cleared
    role          TEXT    NOT NULL,
    content_json  TEXT    NOT NULL,
    model         TEXT    NOT NULL DEFAULT '',
    tokens_in     INTEGER NOT NULL DEFAULT 0,
    tokens_out    INTEGER NOT NULL DEFAULT 0,
    tokens_cached INTEGER NOT NULL DEFAULT 0,
    created_at    INTEGER NOT NULL,
    same_as       INTEGER                        -- a kept message: the row with its content ('' here)
);
CREATE INDEX messages_archive_by_batch ON messages_archive(session_id, batch);
)sql");
}

// v4: heavy slots come in pools ('heavy', and a bigger one for light work such as a single-file
// test): a row counts against its own pool's limit. Older rows are heavy ones.
void v4(SQLite::Database& db) {
    db.exec("ALTER TABLE heavy_slots ADD COLUMN pool TEXT NOT NULL DEFAULT 'heavy';"
            "ALTER TABLE heavy_queue ADD COLUMN pool TEXT NOT NULL DEFAULT 'heavy';");
}

// v5: a 128-bit random secret per session, hex, made on first ask (sessions::secret): the key the
// provider's session id is hashed with, so the id says nothing about the user, path or row id
// (RT1). '' = not made yet: older rows get one when they are resumed.
void v5(SQLite::Database& db) {
    db.exec("ALTER TABLE sessions ADD COLUMN secret TEXT NOT NULL DEFAULT ''");
}

// v6: kv as a table with rowids. Without them SQLite keeps a row whole in the key's tree, so a
// look-up that passes a catalog copy (0.8 to 2.3 MB) reads all of it to compare keys: 0.5 ms a
// look-up instead of 0.04, eight times in each start. Same name, columns and key: an older lol
// still running goes on with it.
void v6(SQLite::Database& db) {
    db.exec(R"sql(
CREATE TABLE kv_by_rowid (
    key           TEXT PRIMARY KEY NOT NULL,
    value         TEXT NOT NULL
);
INSERT INTO kv_by_rowid (key, value) SELECT key, value FROM kv;
DROP TABLE kv;
ALTER TABLE kv_by_rowid RENAME TO kv;
)sql");
}

// v7: the lines a person entered at the prompt, for ↑ in a later lol: `messages` mixes them with
// what lol wrote, and has no command. The order is the id's, so no clock can shuffle it. `repo` is
// sessions.scope, but a worktree of lol's counts as its repository (app::typed_repo).
void v7(SQLite::Database& db) {
    db.exec(R"sql(
CREATE TABLE typed (
    id            INTEGER PRIMARY KEY,
    session_id    INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    repo          TEXT    NOT NULL,
    line_json     TEXT    NOT NULL               -- its pieces, typed and pasted
);
CREATE INDEX typed_by_repo ON typed(repo);
CREATE INDEX typed_by_session ON typed(session_id);
)sql");
}

constexpr std::array<Migration, 7> kMigrations{&v1, &v2, &v3, &v4, &v5, &v6, &v7};

} // namespace

std::span<const Migration> migrations() {
    return kMigrations;
}

} // namespace lol::store::detail
