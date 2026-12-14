# 05 — Subagents and teams (the hive)

**Many agents, one checkout, the file set is the lock.**

## The `task` tool
```json
{ "role": "worker", "prompt": "…", "files_owned": ["src/net/**"], "model": "glm", "background": false }
```
- Runs a full agent loop with the same tools, minus `task` (no nested spawns: depth 1, so the coordinator sees everything and the width cap holds).
- Returns only its final message. That message **is** the deliverable: file:line findings, what it changed, what it ran, what it couldn't do.
- `background: true` → returns an id; the coordinator is woken when it finishes. Many in parallel.
- `files_owned` is enforced: `edit`/`write` outside the set fails with "owned by <agent>, report the collision instead". The one hard guard inside a hive.
- Re-task a live agent with a follow-up (`task {id, prompt}`) instead of spawning a second one on the same paths; it keeps its context.

## Roles → models
From the active team ([02](02-providers-and-profiles.md)): `explore` (read-only tools only), `worker` (edit tools), `judge`/`review` (read-only, different model from the worker when the team has one). A list round-robins: two workers on Kimi, two on GLM.

## Width
Default max 6 concurrent; `--width N`. Machine load is the real limit: heavy commands queue ([06](06-worktrees-and-queues.md)), and each worker runs its **own** files' tests only, at concurrency 1. The repo-wide gate runs once, by the coordinator, at the end.

## Rules lol puts in every brief (from the hive doctrine)
1. Why: what the answer feeds.
2. Exclusive file set + who else is live on which paths.
3. Findings as `file:line` + defect + concrete failure scenario.
4. Permission to drop findings the code contradicts.
5. No git (no add/commit/branch/stash/push): the coordinator owns git.
6. No worktrees, no copies of the repo.
7. Own tests only, concurrency 1; no "affected" commands that diff the whole tree.
8. Stop and report a collision; never edit across the line.
9. Final message is the report; never end on "waiting".

## When to hive
Only for **searching** (broad sweep, you want conclusions not dumps) or **scale** (path-separable work that would take hours serially). A one-file fix is one worker, or the coordinator itself in `-p` small mode.

## Coordinator duties
Owns git, the ledger (`todo`), the gate, the merge. Keeps roster == dispatched set (a named slice nobody runs vanishes). Keeps an UNOWNED bucket for findings outside every set, assigns them at once. After reports land: one pass asking "does A explain B?".

## Limits
Enforcement of `files_owned` covers lol's own edit/write tools; a `bash` that writes files (`sed -i`, generators) is checked after the fact by diffing the tree against the set and reported, not blocked.
