# 07 — Agent

> Part of [overview.md](overview.md). Depends on: 05, 06.

## Files to change (all new)
- `src/lol/prompt/render.{hpp,cpp}` — `{{placeholder}}` rendering over embedded views (contracts § 10).
- `src/lol/agent/context.{hpp,cpp}` — system prompt assembly (`03` § Context assembly): environment block (2-level tree, git status, model id, team), project instructions discovery + lazy subdir loading, skills index, per-model add-ons.
- `src/lol/agent/imports.{hpp,cpp}` — the auto-detect table (`08` § Auto-detect) as data: instructions, commands (md + Gemini toml, `$ARGUMENTS`/`$1`/`{{args}}`, `` !`cmd` ``/`!{cmd}`, `@path`/`@{path}`), subagents, skills, MCP config sources; dedup by realpath + hash; 32 KB budget; lazy subdir and glob-scoped rules.
- `src/lol/agent/loop.{hpp,cpp}` — the turn loop: stream, parallel independent tool calls, queued user messages injected at tool boundaries, Esc cancellation, loop detector (same call ×5), 3-strikes note.
- `src/lol/agent/judge.{hpp,cpp}` — evidence bundle + verdict (contracts § 4), progress tracking, stop rules.
- `src/lol/agent/compact.{hpp,cpp}` — elision then summary (contracts § 11), goal + gaps re-injection.
- `src/lol/agent/subagents.{hpp,cpp}` — `task` tool: roles → models (auto staff), `files_owned` enforcement inside edit/write + post-hoc bash diff check, width limit, follow-ups to live agents, per-agent arenas and usage.
- `src/lol/agent/mailbox.{hpp,cpp}` — per-agent inbox (SPSC/MPSC queue on the agent's strand), `send` tool, delivery at tool boundaries via the reminder channel, `@agent` routing from the REPL, session log lines.
- `src/lol/agent/staff.{hpp,cpp}` — `set_models` tool, NL resolution through config refs.
- `src/lol/agent/commands.{hpp,cpp}` — `/feature`, `/planx`, `/init` (built-in prompts or repo overrides), housekeeping commands.

## Steps
1. Context assembly golden tests on fixture repos, one per ecosystem (`tests/fixtures/repos/{claude,codex,opencode,gemini,cursor,copilot,windsurf,cline,aider,kiro,mixed}`): what loads, order, dedup of `AGENTS.md -> CLAUDE.md`, budget overflow, lazy subdir + Cursor globs.
2. Loop with a scripted fake provider (sequence of Messages): tool round-trips, parallel calls, queued message injection, cancellation.
3. Judge: fake provider returns not_met then met; no-progress climbs the ladder rung by rung (each rung's injected turn asserted), progress resets it, only rung-4 failure stops that thread with a Deferred listing every attempt.
4. Subagents: two workers with disjoint sets edit in parallel; a collision returns the "owned by" error; width cap respected.
5. Compaction: a fake 1M window compacts at 70 %, a fake 200k window only when the next request would not fit, `/autocompact 50%` overrides both, `off` never compacts; `/compact` compacts now; goal and gaps survive every path.

## Tests
`tests/agent_*_test.cpp` (fake provider, temp repos), label `concurrency` for subagents.

## Done when
Fake-provider e2e: `/feature` on a fixture repo with a failing test → edit → test passes → judge met → report has every section of `prompts/system.md` § Communicating.
