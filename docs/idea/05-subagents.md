# 05 — Subagents (the hive)

**Many agents, one checkout, the file set is the lock.**

## The `task` tool
```json
{ "role": "worker", "prompt": "…", "why": "…", "files_owned": ["src/net/**"], "model": "glm", "background": false }
```
- Runs a full agent loop with the same tools, minus `task` (no nested spawns: depth 1, so the coordinator sees everything and the width cap holds).
- Returns only its final message. That message **is** the deliverable: file:line findings, what it changed, what it ran, what it couldn't do.
- `background: true` → returns an id; the coordinator is woken when it finishes. Many in parallel.
- `files_owned` is enforced: `edit`/`write` outside the set fails with "owned by <agent>, report the collision instead". The one hard guard inside a hive.
- Re-task a live agent with a follow-up (`task {id, prompt}`) instead of spawning a second one on the same paths; it keeps its context.

## Dynamic, not a roster
No fixed team. The coordinator spawns what the task needs, when it needs it: zero agents for a one-file fix, three explorers then four workers for a sweep, one reviewer at the end. Each agent is named by role + what it holds (`explore:auth`, `worker:src/net`, `review`), shown in the agent panel with its model and tokens, and gone when its report is in. Width cap 6 at once (`--width N`).

## Mailbox: messages between agents (and you)
Every participant (you, main, each subagent) has a mailbox. One tool: `send {to: "main" | "<agent name>" | "all", text}`. Main's `task {id, prompt}` to an agent that still runs is delivered the same way instead of being refused.
- Delivery at the receiver's **next tool boundary**, as a reminder on its next tool result ([15 § 3](15-contracts.md) reminders channel): never interrupts a running command, never rewrites history, keeps the prompt cache.
- Typical traffic: a worker tells `main` "need `src/api/types.hpp` changed: add field X" (a collision, main reassigns); main tells `all` "contract changed: `Foo::bar` now returns `expected`"; an explorer pings a worker "the bug is in `retry.cpp:88`, not where the brief says".
- **You are in it too.** Type while lol works: the message goes to `main` (Claude Code's queue, kept). `@worker:src/net use the pool, not a new client` goes straight to that agent. Esc interrupts now instead of queueing, and pauses the run ([01](01-cli.md) § Keys): main's step stops, and so does every subagent with its commands, background ones too. A background command (a dev server) goes on; what it reports waits for your next line, because nothing wakes a paused run.
- Mail is advice, not a lock: file ownership is still enforced by the tools; a message never lets an agent edit outside its set.
- Every message is in the session log and shown as one line (`✉ worker:src/net → main: need types.hpp change`).

## Roles → models
Every role runs on main, or with `LOL_AUTO_STAFF=1` on the model lol picks for it ([04](04-commands.md) § Auto staff); your words change it per command ("using glm 5.4"). Tools per role: `explore` read-only, `plan` read-only but for `docs/plans/**`, `worker` edit tools, `judge`/`review` read-only, on another model family than the one that did the work when one is served.

**`plan`** is for a bigger goal: the smartest model reads the repo and writes the plan, with slices a weaker model can carry out (exact files, steps, checks, traps). It is a subagent, not a switch of main's model: main keeps its prompt cache and its context stays free of the exploring, and it gets the plan as files plus a short report. Several models named for workers ("using kimi and glm") → round-robin across parallel workers.

## Width
Default max 6 concurrent; `--width N`. Machine load is the real limit: heavy commands queue ([06](06-worktrees-and-queues.md)), and each worker runs its **own** files' tests only, at concurrency 1. The repo-wide gate runs once, by the coordinator, at the end.

## Rules lol puts in every brief (from the hive doctrine)
1. Why: what the answer feeds, and the slice's own done-criteria (its share of the whole ask).
2. Exclusive file set + who else is live on which paths.
3. Findings as `file:line` + defect + concrete failure scenario.
4. Permission to drop findings the code contradicts.
5. No git (no add/commit/branch/stash/push): the coordinator owns git.
6. No worktrees, no copies of the repo.
7. Own tests only, concurrency 1; no "affected" commands that diff the whole tree.
8. Stop and report a collision; never edit across the line.
9. Final message is the report, in a fixed shape (status · findings · changed · ran · assumed · not done · collisions); never end on "waiting".

## When to hive
Only for **searching** (broad sweep, you want conclusions not dumps) or **scale** (path-separable work that would take hours serially). A one-file fix is one worker, or the coordinator itself in `-p` small mode.

## Coordinator duties
Owns git, the ledger (`todo`), the gate, the merge. Keeps roster == dispatched set (a named slice nobody runs vanishes). Keeps an UNOWNED bucket for findings outside every set, assigns them at once. After reports land: one pass asking "does A explain B?".

## Limits
Enforcement of `files_owned` covers lol's own edit/write tools; a `bash` that writes files (`sed -i`, generators) is checked after the fact by diffing the tree against the set and reported, not blocked.
