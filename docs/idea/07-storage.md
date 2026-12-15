# 07 — Storage

## Where
| Path | Holds | Committed? |
|---|---|---|
| `~/.lol/config.toml` | optional: providers (`url` + `key`), nothing else ([02](02-providers-and-profiles.md)) | n/a |
| `~/.lol/lol.db` | SQLite (WAL): sessions, messages, usage, model catalog cache, default model, heavy slots | n/a |
| `~/.lol/mcp.json` | global MCP servers (Claude Code `.mcp.json` format) | n/a |
| `~/.lol/AGENTS.md` | the user's global instructions (also reads `~/.claude/CLAUDE.md`) | n/a |
| `~/.lol/skills/` | the user's own skills | n/a |
| `<repo>/.claude/` | project commands, skills, agents, worktrees: **lol's default project dir**, so Claude Code and lol share one | yes (minus worktrees) |
| `<repo>/tmp/lol/` | scratch: full tool logs, clones for research, downloaded files. **Used when the repo has `tmp/`**; else `$XDG_CACHE_HOME/lol/<repo-hash>/` | no (`tmp/` ignored) |
| `<repo>/docs/plans/` | plans from `/planx` | yes |

lol never creates `.lol/` inside a repo. It reads `.opencode/`, `.codex/`, `.cursor/rules` if they exist; it writes to `.claude/`.

## `lol.db` schema (sketch)
```sql
sessions   (id, parent_id, cwd, repo_root, branch, scope, title, models_json, model, created_at, updated_at, status,
            message_count, tokens_in, tokens_out, tokens_cached, tokens_subs, cost_usd)   -- counter caches
messages   (id, session_id, seq, role, content_json, model, tokens_in, tokens_out, tokens_cached,
            snapshot_tree, complete, created_at)   -- complete = 0 while a streamed message is partial
usage      (id, session_id, profile, provider, model, tokens_in, tokens_out, tokens_cached, cost_usd, at)
usage_daily(day, profile, provider, model, tokens_in, tokens_out, tokens_cached, cost_usd)  -- rollups of pruned sessions
catalog    (profile, provider, model_id, context, price_in, price_out, fetched_at)
kv         (key, value)                 -- default_model, last_session:<repo>, update_check_at, maintenance_at
heavy_slots(id, pid, pid_start, host, repo, cmd, started_at)
heavy_queue(id, pid, pid_start, host, repo, cmd, requested_at)   -- FIFO waiters for a heavy slot
procs      (id, owner_pid, owner_start, host, pgid, pid, pid_start, cmd, started_at)  -- child groups to reap after a crash
```
`scope` is the retention key (repo root, else cwd). `cost_usd` is NULL while no price is known (shown blank, never `$0`); on a session it includes its subagents, and `tokens_subs` is their tokens.
- Messages are written as they stream: the row exists from the first delta and is checkpointed every 2 s, so a crash loses at most the last 2 s of a partial message. `lol -c` resumes from the DB.
- Large tool outputs are stored truncated (head + tail + path to the full log in `tmp/lol/`). The DB stays small.
- Migrations: `PRAGMA user_version`, forward-only, run on open.

## One process per session
Resuming takes a lock: an `flock` on `~/.lol/locks/<session>.lock`, the file holding pid + process start time for the message. Two `lol -r 1` on one session → the second says `session 1 is live in pid 4821 (window: …)` and opens nothing. The kernel drops the lock when its holder dies, so a `kill -9` never leaves a stale lock and PID reuse cannot fake a live one (an `O_EXCL` file would need a racy stale-takeover).

## Retention: latest 4
- **Sessions: the latest 4 per repo** (per cwd outside a repo). Starting a 5th deletes the oldest's messages and snapshots. `/resume` and `lol -r` show those 4; `lol -c` takes the newest.
- `usage` rows are rolled up into `usage_daily(day, profile, provider, model, tokens…, cost)` before a session is deleted, so `/usage` totals survive pruning.

## Auto maintenance (no command, no config)
Runs once a day, on the first lol start after the `kv.maintenance_at` stamp is > 24 h old, in a background coroutine at idle priority; never delays the prompt.
| Job | Does |
|---|---|
| sessions | enforce the latest-4 rule across every repo seen; drop sessions whose repo dir no longer exists |
| db | `PRAGMA wal_checkpoint(TRUNCATE)`, `PRAGMA optimize`; `VACUUM` when free pages > 25 % |
| logs | rotate `~/.lol/logs/` (5 × 5 MB) |
| scratch | delete files in each known `tmp/lol/` and the cache dir older than 7 days (clones, full tool logs); never anything outside `tmp/lol/` |
| snapshots | delete snapshot stores of pruned sessions; `git gc --prune=now --quiet` on the rest |
| worktrees | **only a suggestion**: startup never deletes a worktree or a branch. For the current repo, each `.claude/worktrees/*` whose branch's work is in the base branch (as commits or as a squash; a closed PR or a deleted upstream is no proof) and that has nothing changed, untracked, or ignored that exists nowhere else is named in the REPL with the `git -C … status --ignored` that shows what is only there now; never with a command that removes it, because an ignored file edited since the look would go with it. Planned, not built: removing them automatically, which first needs a quarantine, because a process still inside a checkout can save there at any moment |
| heavy | delete `heavy_slots` rows whose pid is dead |
| catalog | refetch model lists older than 24 h, lazily on next `/model` |
| update | passive version check ([11](11-release-and-site.md)) |
A job's failure is logged and shown once as a dim banner line; it never blocks a session.

## Limits
One DB per user. Concurrent lol processes are fine (WAL + short transactions); two machines don't share state.
