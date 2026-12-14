# 09 — App wiring

> Part of [overview.md](overview.md). Depends on: 08.

## Files to change
- `src/lol/cli.{hpp,cpp}` — keep the M0 parser (or move to CLI11 if flags grow); add `-q` (queue list), `--queue`, `--max-cost`, `--max-turns`, `--width`, `models`, `--user` for `/mcp add`.
- `src/main.cpp` — dispatch to `src/lol/app/*`.
- `src/lol/app/run.{hpp,cpp}` — REPL and headless runs: stdin as `<stdin>` block, `--json` events (contracts § 6), exit codes (`01`).
- `src/lol/app/worktree.{hpp,cpp}` — `-w`: create under `.claude/worktrees/<name>` on branch `lol/<name>`, copy gitignored `.env*`, run setup if CLAUDE.md names one.
- `src/lol/app/queue.{hpp,cpp}` — `--queue` and `-q`; drain with `[queue] max_runs`.
- `src/lol/app/models.cpp` — `lol models`.
- `src/lol/app/fleet.{hpp,cpp}` — `lol ps`, `lol ps --hosts/-f` (parallel `ssh … lol ps --json`), `lol usage [-f]`, `runs_live` heartbeat ([18](../../../../../idea/18-fleet.md)).
- `src/lol/app/notify.{hpp,cpp}` — `[notify]` events (done, blocked, pr_merged, died) to ntfy / Slack / Discord / Telegram URLs.
- `src/lol/app/startup.{hpp,cpp}` — background start tasks: pre-warm, MCP, catalog, maintenance, update check; signal handling; ordered shutdown (`16` § Startup).
- `tests/e2e/` — fake-provider end-to-end runs of the real binary (provider = local test server replaying fixtures).

## Steps
1. Headless `-p` against fake provider: edit fixture repo, run its test, exit 0; `--json` stream validated against § 6.
2. REPL smoke via pty harness.
3. `-w` creates and reuses a worktree; maintenance later removes it once merged (fixture with a bare remote).
4. Queue: 3 queued runs drain with max 2 concurrent.

## Tests
`tests/e2e/*.cpp` (label `e2e`), `tests/cli_test.cpp`.

## Done when
Overview "Done when" e2e items pass in `bin/check`; live smoke on this repo produces a merged PR.
