# 06 — Worktrees and queues

## Worktrees — one checkout by default, a worktree for a second branch in flight
| Rule | Why |
|---|---|
| Default: work in the checkout you're in | a worktree elsewhere is work nobody sees; `git status` lies |
| A worktree only when a **second branch must be live** (two independent PRs at once, a stacked PR while its base is in CI, a long build beside edits, a throwaway experiment) | not for parallel agents: those share one tree on disjoint files |
| `task {worktree: "<name>"}` runs a worker in one, the same way `lol -w` does; live worktrees capped at one per heavy slot, 2 to 4 ([05](05-subagents.md) § Worktree workers, [decision 015](../decisions/015-worktree-workers.md)) | many PRs in flight from one ask, without a build dir per agent |
| Always `<repo>/.claude/worktrees/<name>` | sibling copies (`../repo-x`) were never cleaned up: GBs and stale branches |
| `lol -w <name>` creates it (`git worktree add .claude/worktrees/<name> -b lol/<name>`), runs there | one command, nothing to remember |
| Cold start handled: copies `.env*` (gitignored ones) from the main checkout, runs the repo's setup if CLAUDE.md names one, in a heavy slot, with a 30 min limit; a repo with submodules gets them checked out (`git submodule update --init --recursive`) in the setup's budget, only when lol has just made the worktree (a fresh checkout: nothing ignored is there yet for the update to overwrite); a reused worktree never gets a submodule command (what a revision the user switched to needs is theirs to check out); a failed update keeps the worktree as it is (nothing is removed: another open may be at work in it); the open fails with git's error and the fix (`git -C <worktree> submodule update --init --recursive`) | a worktree without deps fails its first gate for the wrong reason; a setup is a build |
| Pruned when its branch is merged (or the forge says its PR merged), pushed, unlocked, with no process seen working inside, no commit made on no branch, and every ignored file proven regenerable: moved to `.claude/worktrees/.trash/`, and never further (§ Removal); checked by the daily maintenance ([07](07-storage.md)). An ignored file is regenerable only on evidence: an output listed in the `.ninja_log` of the build tree it sits in (the nearest directory above it holding `CMakeCache.txt` or `build.ninja`), one of CMake's and Ninja's own files at that tree's root (`CMakeCache.txt`, `build.ninja`, `.ninja_deps`, `.ninja_log`, `cmake_install.cmake`, `compile_commands.json`, `CTestTestfile.cmake`), or lol's own scratch `tmp/lol/` ([decision 004](../decisions/004-claude-dir-is-home.md)) outside `tmp/lol/kept/`, plus the top-level `.env*` `lol -w` copied in while the main checkout still holds the same bytes; a directory's name (`CMakeFiles/`, `Testing/`) is no evidence. Any other ignored file (`build/notes.txt`, `build/debug/Testing/notes.txt`, `node_modules/`, a link no build made, an `.env*` anywhere, `tmp/lol/kept/`), and a tracked file git was told not to look at (`assume-unchanged`), keeps the worktree in place, and the prune report and the log name the file. Nothing is copied anywhere: a copy is one more thing to get wrong. Never pruned: a worktree a live agent holds (a shared lock on it; a worker's is let go once its PR has landed), or a branch with no commits of its own yet. A trashed worktree's branch is renamed `lol/trash/<secs>-<name>`, so the name opens fresh; a merged `lol/<name>` with no worktree is made fresh, not joined. A worktree with checked-out submodules is not trashed (git moves none): it stays, and the reason names the command. A worktree whose directory is gone while git still records it (a drive not mounted, a checkout removed by hand) is not opened: lol never drops git's records (they hold the index, staged edits included), and the message names `git worktree remove` for the user; worktrees are always made under the main checkout, never nested | no rot, and no work lost to a process still inside or to work not started |
| The name holds no key (a configured one, or anything shaped like one): refused, the name not quoted, for `lol -w` and `task {worktree}` | it names the branch, which a push publishes |
| Two lols in one checkout: before each of main's requests lol looks for another one with an open run in the same checkout. The later is told to make a worktree of its own before its first change; the earlier, to commit only its own files, by path, and never to switch the branch. Each user gets one line that names the other session and `lol -w <name>` | one checkout has one branch and one index: a commit or a switch by one lands on the other's work |
| `git worktree add` to any other path through `bash` → refused, with the right command | the hygiene guard ([09](09-hygiene.md)) |

`.claude/worktrees/` is added to `.gitignore` by `/init`.

### Removal: yours, never lol's
lol deletes no worktree, no file in one, and no branch in the trash. A check made before a deletion cannot say what someone writes there a moment later, and what is lost then is work nobody can give back; a directory too many costs disk. So a merged worktree is only moved out of the way (git's own `worktree move`, whole, git's record of it too). The daily maintenance names each one in the trash in the log, with how to look at it and the line that removes it (one nobody ever committed to stays in place, named the same way):
```
git -C <it> status --ignored
git -C <repo> worktree remove <it> && git -C <repo> branch -d lol/trash/<secs>-<name>
```
git refuses the first while a tracked file is changed or an untracked one is there, and the second while it finds the branch's commits nowhere else (a squash merge: `-D` once you have looked).

### Stacked branches
When a PR merges, every worktree whose branch holds a commit of that PR's own follows it: the PR's last head, or an earlier one (the parent got commits after the child was cut). Not while the parent is still open: each merge into a child is a push and a CI run, and the child's PR shows only its own change until then.
- The base is merged in, never rebased. On an earlier head the PR's last head is merged first: a squashed base alone would show the parent's later commits as a conflict nobody made. A head only the forge has (its update button) is fetched.
- Two branches cut from a PR that landed before, or from the base, are no stack: nothing is merged.
- Not merged: over uncommitted changes or a merge that is still open, onto a base that adds (or renames onto) a path the worktree ignores, a file where it has an ignored directory included, or on a conflict. The branch stays as it was, and its worker, else main, is told which files and the command.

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
