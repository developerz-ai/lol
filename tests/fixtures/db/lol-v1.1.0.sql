-- lol.db as lol v1.1.0 wrote it: schema v5 (git show v1.1.0:src/lol/store/schema.cpp), the v1.0.0
-- fixture's rows carried up, and the secret session 1 got when v1.1.0 resumed it. The last shape
-- before v1.2's kv by rowid. tests/store_upgrade_test.cpp opens it with HEAD.
-- Never edit: a new shape gets a new fixture.
BEGIN TRANSACTION;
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
INSERT INTO catalog VALUES('work','anthropic','claude-x',200000,3.0,15.0,1765900000000);
INSERT INTO catalog VALUES('work','anthropic','claude-y',1000000,NULL,NULL,1765900000000);
CREATE TABLE heavy_queue (
    id            INTEGER PRIMARY KEY AUTOINCREMENT, -- FIFO order: ids never reused
    pid           INTEGER NOT NULL,
    pid_start     INTEGER NOT NULL,
    host          TEXT    NOT NULL,
    repo          TEXT    NOT NULL,
    cmd           TEXT    NOT NULL,
    requested_at  INTEGER NOT NULL
, pool TEXT NOT NULL DEFAULT 'heavy');
CREATE TABLE heavy_slots (
    id            INTEGER PRIMARY KEY,
    pid           INTEGER NOT NULL,
    pid_start     INTEGER NOT NULL,
    host          TEXT    NOT NULL,
    repo          TEXT    NOT NULL,
    cmd           TEXT    NOT NULL,
    started_at    INTEGER NOT NULL
, pool TEXT NOT NULL DEFAULT 'heavy');
CREATE TABLE kv (
    key           TEXT PRIMARY KEY,
    value         TEXT NOT NULL
) WITHOUT ROWID;
INSERT INTO kv VALUES('autocompact','80%');
INSERT INTO kv VALUES('default_model','work/claude-x');
INSERT INTO kv VALUES('maintenance_at','1765900000000');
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
INSERT INTO messages VALUES(1,1,1,'user','{"role":"user","model":"","provider":"","stop":"end_turn","usage":{"in":0,"out":0,"cache_read":0,"cache_write":0},"parts":[{"type":"text","text":"fix the adder"}]}','',0,0,0,NULL,1,1765900000000);
INSERT INTO messages VALUES(2,1,2,'assistant','{"role":"assistant","model":"claude-x","provider":"anthropic","stop":"tool_use","usage":{"in":120,"out":30,"cache_read":0,"cache_write":0},"parts":[{"type":"text","text":"Reading it."},{"type":"tool_call","id":"t1","name":"read","args":{"path":"calc.sh"}}]}','claude-x',120,30,5,NULL,1,1765900001000);
INSERT INTO messages VALUES(3,1,3,'tool','{"role":"tool","model":"","provider":"","stop":"end_turn","usage":{"in":0,"out":0,"cache_read":0,"cache_write":0},"parts":[{"type":"tool_result","call_id":"t1","content":"echo $(($1 - $2))","is_error":false}]}','',0,0,0,NULL,1,1765900002000);
INSERT INTO messages VALUES(4,1,4,'assistant','{"role":"assistant","model":"claude-x","provider":"anthropic","stop":"end_turn","usage":{"in":120,"out":30,"cache_read":0,"cache_write":0},"parts":[{"type":"text","text":"It subtracts; changing it."}]}','claude-x',120,30,5,NULL,1,1765900003000);
INSERT INTO messages VALUES(5,2,1,'user','{"role":"user","model":"","provider":"","stop":"end_turn","usage":{"in":0,"out":0,"cache_read":0,"cache_write":0},"parts":[{"type":"text","text":"explore"}]}','',0,0,0,NULL,1,1765900004000);
INSERT INTO messages VALUES(6,3,1,'user','{"role":"user","model":"","provider":"","stop":"end_turn","usage":{"in":0,"out":0,"cache_read":0,"cache_write":0},"parts":[{"type":"text","text":"what is 2+2"}]}','',0,0,0,NULL,1,1765900005000);
INSERT INTO messages VALUES(7,3,2,'assistant','{"role":"assistant","model":"claude-x","provider":"anthropic","stop":"end_turn","usage":{"in":10,"out":5,"cache_read":0,"cache_write":0},"parts":[{"type":"text","text":"4"}]}','claude-x',10,5,0,NULL,1,1765900006000);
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
INSERT INTO messages_archive VALUES(1,1,1,1,'user','{"role":"user","model":"","provider":"","stop":"end_turn","usage":{"in":0,"out":0,"cache_read":0,"cache_write":0},"parts":[{"type":"text","text":"before the summary"}]}','claude-x',0,0,0,1765900000500,NULL);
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
, run_json TEXT NOT NULL DEFAULT '', secret TEXT NOT NULL DEFAULT '');
INSERT INTO sessions VALUES(1,NULL,'/work/calc','/work/calc','main','/work/calc','fix the adder','["claude-x"]','work/claude-x',1765900000000,1765900060000,'stopped: lol was closed',4,240,60,10,50,0.0123,'{"run":{"goal":"make the adder add","done_when":["./test.sh exits 0"],"gaps":["test.sh still fails"],"model":"","judged":true,"paused":false,"start_commit":"","stop_commit":"","plan":{"dir":"","open_prs":[],"merged_prs":[],"landed":false,"built":false,"handed_over":false},"decided":[]},"todo":[{"text":"fix calc.sh","status":"in_progress"}]}','00112233445566778899aabbccddeeff');
INSERT INTO sessions VALUES(2,1,'/work/calc','/work/calc','main','/work/calc','explore','["claude-x"]','work/claude-x',1765900001000,1765900002000,'done',1,40,10,0,0,0.001,'','');
INSERT INTO sessions VALUES(3,NULL,'/work/other','','','/work/other','a question','[]','work/claude-x',1765813600000,1765814000000,'done',2,10,5,0,0,NULL,'','');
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
INSERT INTO usage VALUES(1,1,'work','anthropic','claude-x',240,60,10,0.0113,1765900030000);
INSERT INTO usage VALUES(2,2,'work','anthropic','claude-x',40,10,0,0.001,1765900002000);
INSERT INTO usage VALUES(3,3,'work','anthropic','claude-x',10,5,0,NULL,1765814000000);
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
INSERT INTO usage_daily VALUES('2025-12-01','work','anthropic','claude-x',1000,500,100,0.5);
CREATE INDEX sessions_by_scope ON sessions(scope, updated_at) WHERE parent_id IS NULL;
CREATE INDEX sessions_by_parent ON sessions(parent_id);
CREATE INDEX usage_by_session ON usage(session_id);
CREATE INDEX usage_by_at ON usage(at);
CREATE INDEX messages_archive_by_batch ON messages_archive(session_id, batch);
COMMIT;
PRAGMA user_version = 5;
