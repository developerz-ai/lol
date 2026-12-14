# 09 — App wiring

> Part of [overview.md](overview.md). Depends on: 08.

## Files to change
- `src/lol/cli.{hpp,cpp}` — keep the M0 parser; add `--max-cost`, `--max-turns`, `--width`.
- `src/main.cpp` — dispatch to `src/lol/app/*`.
- `src/lol/app/run.{hpp,cpp}` — REPL and headless runs: stdin as `<stdin>` block, `--json` events (contracts § 6), exit codes (`01`).
- `src/lol/app/worktree.{hpp,cpp}` — `-w`: create under `.claude/worktrees/<name>` on branch `lol/<name>`, copy gitignored `.env*`, run setup if CLAUDE.md names one.
- `src/lol/app/models.cpp` — `lol models`.
- `src/lol/app/init.{hpp,cpp}` — `lol init`: presets, hidden key input, live `/v1/models` check, add/replace/remove, default model, writes config 0600 (`01` § Install).
- `src/lol/app/startup.{hpp,cpp}` — background start tasks: pre-warm, MCP, catalog, maintenance, update check; signal handling; ordered shutdown (`16` § Startup).
- `tests/e2e/` — fake-provider end-to-end runs of the real binary (provider = local test server replaying fixtures).

## Steps
1. Headless `-p` against fake provider: edit fixture repo, run its test, exit 0; `--json` stream validated against § 6.
2. REPL smoke via pty harness.
3. `-w` creates and reuses a worktree; maintenance later removes it once merged (fixture with a bare remote).
4. **Zero leftovers**: e2e starts a run with a background dev server, a long `bash`, two subagents and an MCP stdio server, then (a) Esc + `/exit`, (b) `kill -9` of lol. Both: no process of the run alive after 3 s (`/proc` scan by pgid), no zombie, no `tmp/lol` lock or heavy slot held; (b) also checks the next `lol` start reaps anything a crash left.
5. Terminal title + bell update on state changes ([18](../../../../../idea/18-fleet.md)).

## Tests
`tests/e2e/*.cpp` (label `e2e`), `tests/cli_test.cpp`.

## Done when
Overview "Done when" e2e items pass in `bin/check`; live smoke on this repo produces a merged PR.
