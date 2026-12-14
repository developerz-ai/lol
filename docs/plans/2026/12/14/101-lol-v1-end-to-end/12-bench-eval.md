# 12 — Bench and eval

> Part of [overview.md](overview.md). Depends on: 09.

## Files to change (all new)
- `bench/` — `bench/run.sh` + small C++ harness: `lol -v` wall time; idle REPL RSS (pty, 2 s idle, read `/proc/<pid>/status` VmRSS); RSS during a fake-provider run with 6 subagents; first-byte overhead vs the fake server; binary size. Writes `bench/results.json`; compares to `bench/baseline.json` (fail > 20 % regression). Wired into `bin/check` (fast mode) and CI.
- `evals/` — 20 real tasks (bug fix, feature, refactor, test, docs) on public fixture repos pinned by commit, each with a checker script. `evals/run.sh lol|claude` runs headless, records: success (checker), human messages needed (always 0 for lol; count of stops for others), tokens, wall time. Results → `evals/results/<date>.md`.

## Steps
1. Bench harness + baseline from the first green build of slice 09.
2. Pick tasks from public repos (no private code); write checkers.
3. Run both agents with the same model where possible; commit the table.

## Done when
Budgets from `12-architecture.md` met and enforced in CI; eval table committed with lol ≥ Claude Code + /goal on finished tasks at ≤ token cost, or the gap list becomes the next plan.
