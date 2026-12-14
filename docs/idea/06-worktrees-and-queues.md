# 06 — Worktrees and queues

## Worktrees — one checkout by default, a worktree for a second branch in flight
| Rule | Why |
|---|---|
| Default: work in the checkout you're in | a worktree elsewhere is work nobody sees; `git status` lies |
| A worktree only for a **second branch in flight** (two independent PRs) | not for parallel agents: those share one tree on disjoint files |
| Always `<repo>/.claude/worktrees/<name>` | sibling copies (`../repo-x`) were never cleaned up: GBs and stale branches |
| `lol -w <name>` creates it (`git worktree add .claude/worktrees/<name> -b lol/<name>`), runs there | one command, nothing to remember |
| Cold start handled: copies `.env*` (gitignored ones) from the main checkout, runs the repo's setup if CLAUDE.md names one | a worktree without deps fails its first gate for the wrong reason |
| Removed when its PR merges (lol checks on start of any session in the repo) | no rot |
| `git worktree add` to any other path through `bash` → refused, with the right command | the hygiene guard ([09](09-hygiene.md)) |

`.claude/worktrees/` is added to `.gitignore` by `/init`.

## Queues
### 1. Message queue (the REPL)
Typing while the agent works never interrupts it. Enter **queues** the message; lol delivers queued messages at the next tool boundary, as a user turn the model sees immediately (Claude Code's best UX trick, kept). `Esc` instead interrupts now. The queue is visible under the prompt; `↑` edits the last queued one.

### 2. Heavy queue (machine-wide)
Full test suites, typechecks, builds: one box, many repos, many agents. Without a queue they all run at once and time out as fake failures.
- lol classifies a `bash` call as heavy when it matches the repo's gate commands or the `[heavy] patterns` list (`test`, `check`, `verify`, `build`, `tsc`, `cargo`, `ctest`…).
- Heavy calls take a slot from a machine-wide ledger in `~/.lol/lol.db` (`heavy_slots`, SQLite `BEGIN IMMEDIATE`, PID liveness check so a dead holder frees its slot). Slots = f(RAM, cores), overridable.
- If an external `heavy` command exists on PATH, lol defers to it instead (one ledger per machine, shared with Claude Code sessions).
- Waiting is free: the agent is parked, not polling.

### 3. Run queue (background runs)
`lol -p "…" --queue` enqueues a headless run instead of starting it; `lol -p` runs drain the queue up to `[queue] max_runs` concurrent per machine. For "here are 5 things, do them overnight": `lol -p --queue` five times, close the laptop... well, the box.
`lol -q` lists queued/running/done runs with their final one-line report.

## Limits
The heavy classifier is pattern-based; a heavy command it misses runs unqueued. Cross-machine queues are out of scope.
