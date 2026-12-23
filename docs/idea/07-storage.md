# 07 — Storage

## Where
| Path | Holds | Committed? |
|---|---|---|
| `~/.lol/config.toml` | optional: providers (`url` + `key`), nothing else ([02](02-providers-and-profiles.md)) | n/a |
| `~/.lol/lol.db` | SQLite (WAL): sessions, messages, usage, model catalog cache, default model, heavy slots | n/a |
| `~/.lol/mcp.json` | global MCP servers (Claude Code `.mcp.json` format) | n/a |
| `~/.lol/AGENTS.md` | the user's global instructions (also reads `~/.claude/CLAUDE.md`) | n/a |
| `~/.lol/reports/` | bug reports written by `/bug` and `lol bug` ([01](01-cli.md) § Bug reports), 0600; yours to delete | n/a |
| `~/.lol/skills/` | the user's own skills | n/a |
| `~/.lol/data/` | copies of a checkout's SQLite files from before a run that changed them, for 7 days ([09](09-hygiene.md#a-copy-of-your-databases)) | n/a |
| `<repo>/.claude/` | project commands, skills, agents, worktrees: **lol's default project dir**, so Claude Code and lol share one | yes (minus worktrees) |
| `<repo>/tmp/lol/` | scratch: full tool logs, clones for research, downloaded files. **Used when the repo has `tmp/`**; else `$XDG_CACHE_HOME/lol/<repo-hash>/` | no (`tmp/` ignored) |
| `<repo>/docs/plans/` | plans from `/planx` | yes |
| `/tmp/lol-<uid>/scratchpad/<home-hash>-<session>-XXXXXX/` | the session's scratchpad: one-off scripts (`python3 <it>/x.py`) and temp files, named to the model in `# Environment`; in `.trees/` the copies git makes of changed files when a check runs ([09](09-hygiene.md#what-a-check-proves)). Always `/tmp`, never `$TMPDIR`. **Deleted when lol exits**: anything worth keeping goes in the repo or `tmp/lol/` | n/a (never in the repo) |

`~/.lol/` and every directory lol makes in it are 0700, whatever the umask: they hold keys and transcripts. A `~/.lol/` of yours that is open to group or others is closed at the next start that uses it (the target, when it is a symlink); where that fails, lol logs it and goes on. Files lol saves in the scratch are 0600; the scratch directories, and what a command or the model writes there, follow your umask, which lol never changes.

**The scratchpad.** A new directory on every open of a session (a resume too), never reused: `<home-hash>-<session>-XXXXXX`, made like `mkdtemp`. One per open, because whatever deletes a pad (the exit, the guard after a `kill -9`, the daily sweep) then deletes only the one its lol made, never a resume's; a session's subagents share it. Every level is 0700 whatever the umask (`fchmodat` after `mkdirat`, relative to the parent already opened). Always `/tmp`, never `$TMPDIR`: whoever owns that directory could swap our entry in it. `/tmp` and every directory above it must be real directories of root's (or this user's), each sticky or closed to group and others, so nobody else can rename the new entry between the two calls; else there is no scratchpad. The uid in `lol-<uid>`, because a shared `/tmp/lol` could be made or symlinked by another user first: `lol-<uid>` and `scratchpad/` must be real directories (no symlink, opened `O_NOFOLLOW`) owned by this user, and a mode open to others is set back to 0700; else the session has no scratchpad (one log line, no line in the prompt). The home hash (of `~/.lol`), because session ids are per `lol.db`: a test's or a `HOME=…` run's lol never empties this home's. Deletion goes through the directory's own fd, opened when it was made: only when statx proves it is on the mount of the directory above (its `STATX_MNT_ID` equal to the parent's; a pad bind-mounted there is the user's and stays whole), its contents emptied through it (a symlink inside unlinked, never followed; a subdirectory entered only on the same proof, asked of the fd it opened (never of a name a mount could land on after the check), so a mount inside, a bind mount of the same filesystem included, stays; each directory read again from its start after a pass that removed something, never resumed at an offset a removal may have moved; 16 levels deep at exit, 512 in the daily sweep). Before Linux 5.8 statx gives no mount id: nothing is emptied, the sweep logs what stays and `/tmp`'s own cleanup takes it, then its name removed only while the name is still that directory (same device and inode), so a directory moved there in its place is never touched. lol deletes it on every exit it controls (`/exit`, Ctrl-D, the end of `-p`, a SIGTERM, SIGINT or SIGHUP to `-p`). What lol cannot (a SIGTERM to the REPL, a `kill -9`, a crash) the process guard deletes when lol is gone ([16](16-systems-tricks.md)): lol names the pad to it with its device and inode, and the guard keeps it only while the path is still that directory; the daily maintenance takes what is left.

lol never creates `.lol/` inside a repo. It reads `.opencode/`, `.codex/`, `.cursor/rules` if they exist; it writes to `.claude/`.

## `lol.db` schema (sketch)
```sql
sessions   (id, parent_id, cwd, repo_root, branch, scope, title, models_json, model, created_at, updated_at, status, run_json,
            message_count, tokens_in, tokens_out, tokens_cached, tokens_subs, cost_usd,   -- counter caches
            secret)   -- 128 random bits, the key of the session id sent to providers (15 § 2)
messages   (id, session_id, seq, role, content_json, model, tokens_in, tokens_out, tokens_cached,
            complete, created_at)
messages_archive(id, session_id, seq, role, content_json, model, tokens_in, tokens_out, tokens_cached,
            created_at)   -- what compactions rewrote away, up to 8 MiB of JSON per session, oldest out first
usage      (id, session_id, profile, provider, model, tokens_in, tokens_out, tokens_cached, cost_usd, at)
usage_daily(day, profile, provider, model, tokens_in, tokens_out, tokens_cached, cost_usd)  -- rollups of pruned sessions
catalog    (profile, provider, model_id, context, price_in, price_out, fetched_at)
kv         (key, value)                 -- default_model, update.checked_at, update.latest, maintenance_at,
                                        -- forge:<repo root> (did gh work here at the last start),
                                        -- repo:<main checkout> (what was measured there, below), …
heavy_slots(id, pid, pid_start, host, repo, cmd, started_at)
heavy_queue(id, pid, pid_start, host, repo, cmd, requested_at)   -- FIFO waiters for a heavy slot
procs      (id, owner_pid, owner_start, host, pgid, pid, pid_start, cmd, started_at)  -- child groups to reap after a crash
```
`scope` is the retention key (repo root, else cwd). `cost_usd` is NULL while no price is known (shown blank, never `$0`); on a session it includes its subagents, and `tokens_subs` is their tokens.
- `run_json` = the unfinished run (goal, done-when, gaps, its command's model, how far its plan got, paused or not, what was uncommitted before it, what it did so far), the todo list ([04](04-commands.md) § `/resume`) and what the stored messages were last sent behind (`sent`: model, environment block, hashes of prompt and tools, when), written only together with the messages, so a resume within the hour finds the vendor's cache ([02](02-providers-and-profiles.md) § Wire layer).
  - `so_far` = the files its agents changed with the lines their calls reported, the checks it ran, its time at work, and `usage_after`: the session's last `usage` row before it. What it cost is the sum of the session's rows after that one, never a second count. Saved with the run, at every completed step. A lol before v1.3 leaves it out when it writes the run: the next one then says what is unknown.
- Messages are saved after every completed tool exchange and at the end of every run, so a crash loses the step in flight and nothing before it. `lol -c` resumes from the DB. Planned, not built: storing a reply while it streams (`complete` = 0 until it ends).
- Text is stored as valid UTF-8 (bad bytes → U+FFFD); a row that cannot be read (a damaged disk, a part a newer lol wrote) costs that message, never the session: a line stands in its place, a tool call or result left without its other half is mended, signed thinking behind it is dropped, and lol says so at the resume. The first save of the resumed session replaces the stored rows in one transaction; until then the next resume finds the same. `-c` runs in the session's stored cwd when it still exists inside the same repo; else one reminder names the old and the new directory.
- Large tool outputs are stored truncated (head + tail + path to the full log in `tmp/lol/`). The DB stays small.
- Migrations: `PRAGMA user_version`, forward-only, run on open; a database from a newer lol is refused with a pointer to `lol update`. `tests/store_upgrade_test.cpp` opens databases written by v0.1.0, v0.1.3, v1.0.0 and v1.1.0 with every build, and kills a lol at each step of the last migration ([decision 014](../decisions/014-v1-stability.md)). Migrations only add (a table, or a column with a default; v6 alone rebuilt one, `kv`, with the same name, columns and key; it only makes look-ups faster, so a disk without room for the copy keeps the old one until a later start), so an older lol still running beside a newer one keeps working; what it opens `lol.db` for only later it does without (its heavy commands run without a slot, the daily maintenance is left to the newer one). One that would rewrite a table does not belong there: the user is waiting (so `messages.snapshot_tree` stays, unused). The `catalog` table is unused too: the model lists are in `kv`.

## One process per session
Resuming takes a lock: an `flock` on `~/.lol/locks/<session>.lock`, the file holding pid + process start time for the message. Two `lol -r 1` on one session → the second says `session 1 is live in pid 4821 (window: …)` and opens nothing. The kernel drops the lock when its holder dies, so a `kill -9` never leaves a stale lock and PID reuse cannot fake a live one (an `O_EXCL` file would need a racy stale-takeover). Another lol's probe never makes a free session look live: it takes the lock shared, which only a real holder refuses, so taking the lock waits up to 5 s for a probe and 50 ms for a holder that is letting go.

## Retention: a week, then the latest 4
- **Sessions: every one used in the last 7 days, then the latest 4 per repo** (per cwd outside a repo; [decision 020](../decisions/020-session-retention.md)): a busy day must not push out yesterday's work. The day's maintenance deletes what is older than a week and past the 4, with its messages, each session in a transaction of its own; a start deletes nothing, so a session may be listed up to a day longer. Kept: the newest session, whatever it is, then the newest unfinished runs, then the newest finished ones. **An unfinished judged run used in the last 14 days is never pruned** and does not count against the 4: it is days of work a resume picks up. Past 14 days unused, it is one of the 4 like any other. `/resume` and `lol -r` show every session retention keeps, newest first (the picker scrolls); `lol -c` takes the newest one no other window holds.
- **Only a session that was used counts**: one with a message or with a run. A lol that was opened and closed without one deletes its session as it exits; after a kill, the day's maintenance does, unless a running lol holds its lock. So opening lol never costs a conversation.
- **Used last is an order, not only a time**: a session used after its clock went back (two systems on one machine, a VM that slept) is stored as used 1 ms after the newest other one of its repo, so `lol -c`, the list and retention still take it for the newest.
- `usage` rows are rolled up into `usage_daily(day, profile, provider, model, tokens…, cost)` before a session is deleted, so `/usage` totals survive pruning.

## What lol remembers of a repository
At the end of every run, one row (`kv`, `repo:<main checkout>`: a linked worktree has no row of its own) takes up what the run's tool results proved, and the next session there reads it in its environment block ([03](03-agent-loop.md) § Context assembly). Nothing a model wrote is in it ([decision 024](../decisions/024-repository-memory.md)).
| Fact | Proof | Gone |
|---|---|---|
| a check that runs all of something, how it ended and its time: the 4 newest | its exit code, when the line shows it. Of several commands on one line each check counts when the line was green; when it was red nobody knows which one was. The time is of the last green run that had the line to itself, without a wait for a heavy slot | 30 days unseen; at once when it ends in 126 or 127 |
| flaky, the 2 newest narrower checks too (one test, one filter: news to the next run only when it is flaky) | the same check ended both ways on the same files (the id of git's tree), one right after the other, with no command in between that may have changed something, and nobody else at work there | with its check, or after 20 greens in a row |
| a slow command: the 4 newest | it is no check, had the line to itself and took 60 s or more. Not one whose time is up to another machine (`curl`, `ssh`, `gh`, …) | 14 days |
| a missing program: the 8 newest | the shell did not find it, or `which` or `command -v` was asked for it, and it is not on `PATH` at that moment | when it is on `PATH` at the next start; 14 days |

- **What is kept is a command, never its output**, and only one that says all by itself: up to 120 printable ASCII characters, without a variable, a URL, a path outside the repository, a word a password goes with (`pass`, `secret`, `--token x`, `KEY=x`) or 20 letters and digits in a row. A row is checked by the same rules when it is read.
- **One line of 600 bytes at most**: what does not fit is left out, the flaky narrow checks first, then the slow commands, then the oldest suites.
- **Two lols in one repository**: the row is read, added to and written by compare-and-swap, three tries. A damaged row counts as empty; one that a newer lol wrote is neither read nor written.
- A run that is killed (`kill -9`) takes what it learned with it; what was known before stays.

## Auto maintenance (no command, no config)
Runs once a day: on the first lol start after the `kv.maintenance_at` stamp is > 24 h old, then every 24 h while the process lives, on a thread of its own; never delays the prompt. What walks directories (scratch, scratchpads, worktrees) runs at `SCHED_BATCH`, nice 19 and the lowest I/O priority. What writes `lol.db` does not: a thread parked at nice 19 in the middle of a write holds the lock that the run's own saves wait for (measured on a loaded box: a median of 0.3 s, up to 1.9 s, at the day's first start). Each job stamps `kv.maintenance_at.<job>`: a run cut short (a quick `lol -p`) goes on next time with the jobs not done in 24 h. A stamp in the future counts as stale; an unreadable directory in scratch is skipped.
| Job | Does |
|---|---|
| sessions | enforce the week-then-latest-4 rule across every repo seen; drop sessions unused for 7 days whose repo dir no longer exists while its parent does (a missing mount keeps them) |
| db | `PRAGMA wal_checkpoint(TRUNCATE)`, `PRAGMA optimize`; `VACUUM` when free pages > 25 % of a lol.db over 64 MiB and no other lol holds a session, its temp on disk, a checkpoint after; `journal_size_limit` 64 MiB |
| logs | no job: the logger itself keeps five files of 5 MB (`lol.log`, `lol.1.log` … `lol.4.log`) in `~/.lol/logs/`, and nothing else there is ever touched |
| scratch | delete files in each known `tmp/lol/` and the cache dir older than 7 days (clones, full tool logs); never anything outside `tmp/lol/`, nor a `kept/` directory in it: files of yours, moved there instead of deleted ([09](09-hygiene.md)), nor what is mounted there (told by the mount's id; a kernel before 5.8 has none, and then no directory in it is entered). A file it may not remove (a container's, written as root) stays and is counted in the log; the rest goes |
| scratchpads | delete this home's scratchpads older than a day whose session no lol holds (the lock): what a killed or crashed lol left; a resume made its own, so none is in use. Only when `lol-<uid>` and `scratchpad/` are real dirs of this user's, each removed through its fd; the log names each pad that could not wholly go (`scratchpad <name>: N entries left`) |
| worktrees | prune with a quarantine: a worktree under `.claude/worktrees/` whose branch is merged (squashed and rebased PRs too), with no live session lock, no process inside and every ignored file proven regenerable ([06](06-worktrees-and-queues.md) § What can be made again: one rule per tool) moves to `.claude/worktrees/.trash/`, whole. A day later it is emptied there, file by file, of what is no only copy (its bytes are in its branch's commit, or that same evidence); it goes when nothing else was in it, and else the log names what is left ([06](06-worktrees-and-queues.md) § Removal). No branch is deleted, nothing is copied. A dirty, unmerged or unpushed one, or one holding any ignored file without that evidence (the report names it), is reported and left |
| heavy | delete `heavy_slots` rows whose pid is dead (and this process's own whose release failed on a full disk; its next heavy command does the same) |
| catalog | no job: a model list older than 6 h is refreshed in the background when lol uses it ([02](02-providers-and-profiles.md) § Fresh without waiting) |
| update | no job: the REPL checks for a new version on a thread of its own, at most daily (`kv` `update.checked_at`, `update.latest`; [11](11-release-and-site.md)) |
A job's failure is logged and shown once as a dim banner line; it never blocks a session.

## Limits
One DB per user. Concurrent lol processes are fine (WAL + short transactions); two machines don't share state.
