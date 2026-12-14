# 04 — Store

> Part of [overview.md](overview.md). Depends on: 01.

## Files to change (all new)
- `src/lol/store/db.{hpp,cpp}` — SQLiteCpp wrapper: open `~/.lol/lol.db` with the pragmas in `docs/idea/16-systems-tricks.md` § SQLite; migrations by `PRAGMA user_version` (forward-only, each a function); single writer strand; prepared-statement cache.
- `src/lol/store/sessions.{hpp,cpp}` — sessions/messages CRUD (`content_json` = contracts § 1 message), latest-4 retention + `usage_daily` rollup (`docs/idea/07-storage.md`).
- `src/lol/store/usage.{hpp,cpp}` — usage rows, per-session/subagent sums for the status line.
- `src/lol/store/kv.{hpp,cpp}`, `catalog.{hpp,cpp}`, `heavy.{hpp,cpp}` (ledger + dead-pid sweep, contracts § 8), 
- `src/lol/store/maintenance.{hpp,cpp}` — the daily jobs table in `07` (sessions, db, logs, scratch, snapshots, worktrees, heavy, catalog stamp).
- `src/lol/store/snapshots.{hpp,cpp}` — private git object store for `/undo` (contracts § 12), shelling out to `git`.

## Steps
1. Schema v1 = `07` sketch + `usage_daily` + `messages.snapshot_tree`; counter caches on `sessions` updated in the insert transaction (test: totals equal `SUM()` over rows after 1k random inserts, incl. subagent rollup).
2. Retention test: create 6 sessions in one repo → 4 remain, usage totals unchanged.
3. Heavy ledger: two processes contend (test forks) → slot count respected; killed holder freed.
4. Maintenance: each job idempotent, safe on an empty DB, never touches paths outside `tmp/lol/` and `.claude/worktrees/` (test with a temp HOME and temp repos).

## Tests
`tests/store_*_test.cpp`; run under TSan for the writer strand.

## Done when
Crash test (SIGKILL mid-stream in a child process) → session resumes with ≤ 2 s loss; DB of 4 sessions × 500 messages < 20 MB.
