# 06 — Worktrees and queues

## Worktrees — one checkout by default, a worktree for a second branch in flight
| Rule | Why |
|---|---|
| Default: work in the checkout you're in | a worktree elsewhere is work nobody sees; `git status` lies |
| A worktree only when a **second branch must be live** (two independent PRs at once, a stacked PR while its base is in CI, a long build beside edits, a throwaway experiment) | not for parallel agents: those share one tree on disjoint files |
| `task {worktree: "<name>"}` runs a worker in one, the same way `lol -w` does; live worktrees capped at one per heavy slot, 2 to 4 ([05](05-subagents.md) § Worktree workers, [decision 015](../decisions/015-worktree-workers.md)) | many PRs in flight from one ask, without a build dir per agent |
| Always `<repo>/.claude/worktrees/<name>` | sibling copies (`../repo-x`) were never cleaned up: GBs and stale branches |
| `lol -w <name>` creates it (`git worktree add .claude/worktrees/<name> -b lol/<name>`), runs there | one command, nothing to remember |
| Cold start handled: copies `.env*` (gitignored ones) from the main checkout, runs the repo's setup if CLAUDE.md names one, in a heavy slot, with a 30 min limit | a worktree without deps fails its first gate for the wrong reason; a setup is a build |
| Pruned when its branch is merged (or the forge says its PR merged), pushed, unlocked, with no process inside and every ignored file proven regenerable: moved to `.claude/worktrees/.trash/`, removed after 7 days: first renamed in one step to `.trash/deleting-<name>` (the old path then opens nothing), then every process of this user is looked into, its open fds, working directory and file mappings (`/proc/*/fd`, `/proc/*/cwd`, `/proc/*/maps`); anything under the renamed dir, or a process of this user whose entries cannot be read (a non-dumpable one: EACCES, EPERM; one that exited meanwhile holds nothing), moves it back and keeps it, reported. Only the prune's own lock is not counted. Only then do the checks run again and it is removed; checked by the daily maintenance ([07](07-storage.md)). An ignored file is regenerable only on evidence: an output listed in the `.ninja_log` of the build tree it sits in (the nearest directory above it holding `CMakeCache.txt` or `build.ninja`), one of CMake's and Ninja's own files at that tree's root (`CMakeCache.txt`, `build.ninja`, `.ninja_deps`, `.ninja_log`, `cmake_install.cmake`, `compile_commands.json`, `CTestTestfile.cmake`), or lol's own scratch `tmp/lol/` ([decision 004](../decisions/004-claude-dir-is-home.md)) outside `tmp/lol/kept/`, plus the top-level `.env*` `lol -w` copied in while the main checkout still holds the same bytes; a directory's name (`CMakeFiles/`, `Testing/`) is no evidence. Any other ignored file (`build/notes.txt`, `build/debug/Testing/notes.txt`, `node_modules/`, a link no build made, an `.env*` anywhere, `tmp/lol/kept/`) keeps the worktree in place: never trashed, never deleted, and the prune report names the file. Nothing is copied anywhere: a copy is one more thing to get wrong. So on a machine where a non-dumpable process of the user's runs (an ssh or gpg agent, a sandboxed browser), the trash is not emptied: it stays recoverable, and reported. A stacked branch is not merged onto its new base when the base adds (or renames onto) a path the worktree ignores: the restack stops and names the file. Never pruned: a worktree a live agent holds (a shared lock on it), or a branch with no commits of its own yet | no rot, and no work lost to a process still inside or to work not started |
| `git worktree add` to any other path through `bash` → refused, with the right command | the hygiene guard ([09](09-hygiene.md)) |

`.claude/worktrees/` is added to `.gitignore` by `/init`.

## Queues
### 1. Message queue (the REPL)
Typing while the agent works never interrupts it; it's mail to `main` ([05](05-subagents.md) § Mailbox), and `@<agent> …` mails one subagent directly. Enter **queues** the message; lol delivers queued messages at the next tool boundary, as a user turn the model sees immediately (Claude Code's best UX trick, kept). `Esc` instead interrupts now and pauses the run ([01](01-cli.md) § Keys); a queued line then continues it at once. A queued command that starts a run (`/feature …`) is not mail: it runs after the current one. The queue is visible under the prompt; `↑` edits the last queued one.

### 2. Heavy queue (machine-wide)
Full test suites, typechecks, builds: one box, many repos, many agents. Without a queue they all run at once and time out as fake failures.
- lol classifies a `bash` call by the program of each simple command (after env assignments and launchers like `time`, `timeout`, `nice`, `heavy`, `npx`, `uv run`, `python -m`): build tools, `cmake --build`, `cargo|go|dotnet … build|check|test` and suite scripts are heavy; a test runner aimed at one file or one filter is small and takes a slot of a second, larger pool of `max(2, min(cores / 2, (RAM GB − 4) / 2))`; arguments never count (`grep -r test` is light). Full rules: [15 § 3](15-contracts.md).
- Heavy calls take a slot from a machine-wide ledger in `~/.lol/lol.db` (`heavy_slots`, SQLite `BEGIN IMMEDIATE`, PID liveness check so a dead holder frees its slot). Slots = f(RAM, cores).
- If an external `heavy` command exists on PATH, lol defers to it instead (one ledger per machine, shared with Claude Code sessions).
- Waiting is free: the agent is parked; lol checks the ledger every 2 s, no model call.

## Limits
The heavy classifier reads command words, not what a script does inside: a heavy command behind an unknown wrapper runs unqueued. Cross-machine queues are out of scope.
