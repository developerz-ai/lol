# 07 — Storage

## Where
| Path | Holds | Committed? |
|---|---|---|
| `~/.lol/config.toml` | profiles, providers, aliases, teams ([02](02-providers-and-profiles.md)) | n/a |
| `~/.lol/lol.db` | SQLite (WAL): sessions, messages, usage, model catalog cache, default model, heavy slots, run queue | n/a |
| `~/.lol/AGENTS.md` | the user's global instructions (also reads `~/.claude/CLAUDE.md`) | n/a |
| `~/.lol/skills/` | the user's own skills | n/a |
| `<repo>/.claude/` | project commands, skills, agents, worktrees: **lol's default project dir**, so Claude Code and lol share one | yes (minus worktrees) |
| `<repo>/tmp/lol/` | scratch: full tool logs, clones for research, downloaded files. **Used when the repo has `tmp/`**; else `$XDG_CACHE_HOME/lol/<repo-hash>/` | no (`tmp/` ignored) |
| `<repo>/docs/plans/` | plans from `/planx` | yes |

lol never creates `.lol/` inside a repo. It reads `.opencode/`, `.codex/`, `.cursor/rules` if they exist; it writes to `.claude/`.

## `lol.db` schema (sketch)
```sql
sessions   (id, cwd, repo_root, branch, title, team, model, created_at, updated_at, status)
messages   (id, session_id, seq, role, content_json, model, tokens_in, tokens_out, tokens_cached, created_at)
usage      (id, session_id, profile, provider, model, tokens_in, tokens_out, tokens_cached, cost_usd, at)
catalog    (profile, provider, model_id, context, fetched_at)
kv         (key, value)                 -- default_model, last_session:<repo>, update_check_at
heavy_slots(id, pid, host, repo, cmd, started_at)
runs       (id, cwd, prompt, model, status, report, created_at, started_at, finished_at)
```
- Messages are written as they stream (a crash loses at most one partial chunk). `lol -c` resumes from the DB.
- Large tool outputs are stored truncated (head + tail + path to the full log in `tmp/lol/`). The DB stays small.
- Migrations: `PRAGMA user_version`, forward-only, run on open.

## Limits
One DB per user. Concurrent lol processes are fine (WAL + short transactions); two machines don't share state.
