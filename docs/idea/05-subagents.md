# 05 — Subagents (the hive)

**Many agents, one checkout, the file set is the lock.**

## The `task` tool
```json
{ "role": "worker", "prompt": "…", "why": "…", "files_owned": ["src/net/**"], "model": "glm", "topic": "auth", "worktree": "pr-2", "thinking": "low", "background": false }
```
- Runs a full agent loop with the same tools, minus `task`: only main spawns, two levels ([decision 015](../decisions/015-worktree-workers.md)), so the coordinator sees everything and the width holds. A worker that needs more hands asks main by mail.
- Its system prompt is `prompts/subagent.md`, rendered for its role; the task text is its first message.
- Main orchestrates: it is the one agent that talks to the user, and delegates only when it pays ([00](00-thesis.md) § Principles 1). A worker never asks the user (its `ask` is refused): it reports the gap to main (`Status: blocked`, the question under `Not done`), and main asks, stops or decides ([decision 017](../decisions/017-ask-at-the-start.md)).
- `thinking: off | low | medium | high` sets the worker's reasoning for this spawn or follow-up: low for mechanical work (renames, moving code, running gates), raised for hard decisions (design, a hard bug, review); a cheap model needs one level more. Unset: the tier and role default ([02](02-providers-and-profiles.md) § Reasoning). A model that cannot reason ignores it, and the result says so once.
- Returns only its final message. That message **is** the deliverable: file:line findings, what it changed, what it ran, what it couldn't do.
- `background: true` → returns an id; the coordinator is woken when it finishes. Many in parallel. **Several tasks in one reply, or one while others are out, go to the background whatever they ask**: main must stay reachable for the user and for each report as it lands; reports arrive one by one, not when the last one ends. Each says who is still out (`finished (still at work: worker:src/net): …`, `finished (nobody else at work): …`), so main gives out the next slice without asking. The answer to a background `task` says that main ends its turn when it has nothing else to do and never polls: a watched worker is no faster, and each look re-sends main's whole context. Words do not stop every model: from the third message in a row to an agent that has said nothing since, the message still goes out at once, but main's answer waits for news (a mail, a line of yours, at most 60 s). A worker that ends without a report (`stopped early`: its model is gone, or lol had to end its turn, [03](03-agent-loop.md) § Errors) says what it left in its files; they are free at once, for a follow-up that keeps its context or for another agent. Re-aim a running worker by mail (`task {id}`) rather than a second one.
- **One agent alone, in the foreground, holds main only until main is wanted.** Its report is the call's own result and costs no turn of its own. When you type a line, or lol has word that the agent hangs (below), the call returns at once, the agent works on in the background, and its report comes as mail. Main reads your line with that result, once, and passes on what the agent has to know. What the agent itself writes to main waits for its report: a turn of main's for each word would cost more than it brings. When nobody types, nothing changes and nothing is spent.
- `files_owned` is enforced: a write outside the set fails with "<path> is owned by <agent>, report the collision instead: send {…}", checked where the bytes land, whatever name the tool was called by. Overlap between claims is decided glob against glob, in memory; a glob of more than 256 `{a,b}` alternatives is refused (split it). The one hard guard inside a hive.
- `task {id, stop: true}` ends an agent now, as an Esc does (no `prompt`: every other call needs one): its report says what it left, its files are free, and a follow-up goes on with its context. One still waiting for a slot leaves the line: its report comes at once, with the mail it never read. Nothing waits without end for one that hangs: main is told by mail when an agent has been at one step (a reply, a command) for 15 min, and again each time that doubles; a message to one that has been for 2 min says so too.
- Re-task a live agent with a follow-up (`task {id, prompt}`) instead of spawning a second one on the same paths; it keeps its context. While that follow-up waits for a slot, more words to it are read when it starts; to an agent that has just ended, whose work lol is looking over, main is told to send it after the report.

## Dynamic, not a roster
No fixed team. The coordinator spawns what the task needs, when it needs it: zero agents for a one-file fix, three explorers then four workers for a sweep, one reviewer at the end. Each agent is named by role + what it holds (`explore:auth` from `topic`, else from the prompt; `worker:src/net`; `review`), shown in the agent panel with its model (`router/gpt-6.2-sol[400k]`), tokens and output speed ([10](10-ui.md) § Layout), and gone when its report is in. Width sized to the machine (cores, heavy slots; § Width); `--width N` caps it.

## Mailbox: messages between agents (and you)
A member leaves the post office when its agent stops, or is cancelled before it began: mail sent later is refused; mail it never read is appended to its report.
Every participant (you, main, each subagent) has a mailbox. One tool: `send {to: "main" | "<agent name>" | "all", text}`. Main's `task {id, prompt}` to an agent that still runs is delivered the same way instead of being refused.
- Delivery at the receiver's **next tool boundary**, as a reminder on its next tool result ([15 § 3](15-contracts.md) reminders channel): never interrupts a running command, never rewrites history, keeps the prompt cache.
- Typical traffic: a worker tells `main` "need `src/api/types.hpp` changed: add field X" (a collision, main reassigns); main tells `all` "contract changed: `Foo::bar` now returns `expected`"; an explorer pings a worker "the bug is in `retry.cpp:88`, not where the brief says".
- **You are in it too.** Type while lol works: the message goes to `main` (Claude Code's queue, kept). `@worker:src/net use the pool, not a new client` goes straight to that agent. Esc interrupts now instead of queueing, and pauses the run ([01](01-cli.md) § Keys): main's step stops, and so does every subagent with its commands, background ones too. A background command (a dev server) goes on; what it reports waits for your next line, because nothing wakes a paused run.
- Mail is advice, not a lock: file ownership is still enforced by the tools; a message never lets an agent edit outside its set.
- Every message is in the session log and shown as one line (`✉ worker:src/net → main: need types.hpp change`).

## Roles → models
A role file's `model:` (`.claude/agents/*.md`) is matched as `/model` matches one (`opus`, `glm 5.4`); `inherit` or none means the staff's pick, and one that matches nothing does too, said once in one line. Every other role runs on the model lol picks for it ([04](04-commands.md) § Auto staff; `LOL_AUTO_STAFF=0`: on main); your words change it per command ("using glm 5.4"). Tools per role: `explore` read-only (it may own one report file), `plan` read-only but for `docs/plans/**`, `worker` edit tools only inside `files_owned` or its worktree (none: read-only), `advisor` no tools and no repo context (main's brief in, advice out, on the planner's model; rare: a hard question or a second opinion; a follow-up continues it, a new one starts clean), `judge`/`review` read-only, on another model family than the one that did the work when one is served.

**`plan`** is for a bigger goal: the smartest model reads the repo and writes the plan, with slices a weaker model can carry out (exact files, steps, checks, traps). It is a subagent, not a switch of main's model: main keeps its prompt cache and its context stays free of the exploring, and it gets the plan as files plus a short report. Several models named for a role ("using kimi and glm", "opus, gpt 6.2 plans") → its parallel agents rotate across them, each call falling back through the rest; ` then ` names models that only stand in ([04](04-commands.md) § Dynamic). The plan also picks each seat's model: its seat table's `Model` cell says `cheap` (the default: the team's worker), `strong` (the planner's model, for a `Hard:` seat), or a model the user's words named; the coordinator dispatches the seat on it (`task {model}`). Its seats land in as few PRs as the work allows, since each PR costs a full CI run and a review round. A tier, not a vendor id, because a plan is executed later and on whatever profile is in use then.

## Worktree workers
`task {worktree: "<name>"}` runs a worker on its own branch `lol/<name>` in `.claude/worktrees/<name>`, created or joined as `lol -w` does ([06](06-worktrees-and-queues.md), [decision 015](../decisions/015-worktree-workers.md)). Only when a second branch must be live at the same time: two independent PRs in flight, a stacked PR built while its base is in CI or review, a long build of one branch while another is edited, a throwaway experiment. Not for one PR, disjoint files, exploration or PRs one after another: each worktree costs a build dir and a cold build.
- That worker owns its PR end to end: build, gate, push, review, land; git is allowed to it inside its worktree only. Its ownership claim lives under its worktree.
- Its report is the PR's ledger line plus its status line, so main keeps one line per PR.
- Live worktrees are capped at one per heavy slot, between 2 and 4; past the cap the spawn is refused with the live names.
- When a PR merges, its base is merged (never rebased) into every worktree stacked on it, on its last head or an earlier one ([06](06-worktrees-and-queues.md) § Stacked branches), and that worker, else main, is told to push. Not while a worker is at work in that worktree, whichever one it is: it is told to merge at a clean point of its own.
- Once its own PR has landed a worker's worktree is let go, so pruning may take it while the run goes on; a follow-up opens it again.

## Races
`task {worktree: "parser", model: "kimi k3, glm 5.4, deepseek 4", check: "pytest -q tests/test_csv.py", prompt}`: several models named, so they race ([decision 024](../decisions/024-race.md)). Two to four workers do the same item, each alone in a worktree of its own from the commit main stands on, whatever main commits meanwhile. What main has not committed they do not see; the answer to the call says how many files that is. When to do it and how to take the best: `skill race`.
- **lol grades, nobody's word counts.** When an entrant's agent has ended lol runs `check` in its worktree, behind the heavy queue, for 30 min at most, with no provider key. Exit 0 is green.
- **The clock.** From the first green that proves something (it changed files, and took no line out of a file the check names) the others have as long again as it took, at least 2 min. Then they are stopped and graded as they are.
- **One mail, always.** It comes when the last one is graded: a row for each, best first (green, its check's time, its diff, what it left uncommitted; red with the last line of the output; no result with the reason), then what each says of its work, 600 bytes at most. An entrant whose worktree, model or check failed is a row like the others. Several greens whose check takes less than 20 s are timed three times more, in turns, and the median counts: the first time was beside agents still at work. One that is red then is red.
- **Entrants commit, and that is all.** No `pr_write`, no `mcp`; whatever they run cannot push, and `gh` has no login there. Main merges one of them.
- An entrant runs on its own model alone; one that is down has no result. Of all of them only the model that is ahead counts as having done the work, for the choice of the judge ([04](04-commands.md) § Auto staff).
- The cap on live worktrees does not hold for a race when no other is live. An Esc, or `task {id: "parser", stop: true}`, ends all of it: nothing is graded any more, one mail says so, and the worktrees stay as they are.
- In the panel each entrant's row says how it stands: the clock, `grading`, `green 0.21 s`, `red exit 1`, then its place ([10](10-ui.md) § Layout).

## Width
By machine: `clamp(cores / 2 + 2 × heavy slots, 6, 32)` at once; `--width N` caps it. Machine load is the real limit: heavy commands queue ([06](06-worktrees-and-queues.md)), and each worker runs its **own** files' tests only, at concurrency 1. The repo-wide gate runs once, by the coordinator, at the end.

## Rules lol puts in every brief (from the hive doctrine)
1. Why: what the answer feeds, and the slice's own done-criteria (its share of the whole ask).
2. Exclusive file set + who else is live on which paths.
3. Findings as `file:line` + defect + concrete failure scenario.
4. Permission to drop findings the code contradicts.
5. No git that writes (add, commit, branch, stash, checkout, reset, push): the coordinator owns git. Reading it is fine, and is how a review starts: `read {diff}` needs no shell, which explore and review agents do not have. A worktree worker is the exception, inside its own worktree.
6. No worktrees of its own making, no copies of the repo.
7. Own tests only, concurrency 1; no "affected" commands that diff the whole tree.
8. Stop and report a collision; never edit across the line.
9. Final message is the report, in a fixed shape (status · findings · changed · ran · assumed · not done · collisions); never end on "waiting".

## When to hive
Only for **searching** (broad sweep, you want conclusions not dumps) or **scale** (path-separable work that would take hours serially). A one-file fix is one worker, or the coordinator itself in `-p` small mode.

## Coordinator duties
Owns git, the ledger (`todo`), the gate, the merge. Keeps roster == dispatched set (a named slice nobody runs vanishes). Keeps an UNOWNED bucket for findings outside every set, assigns them at once. After reports land: one pass asking "does A explain B?".

## Limits
Enforcement of `files_owned` covers lol's own edit/write tools; a `bash` that writes files (`sed -i`, generators) is checked after the fact by diffing the tree against the set and reported, not blocked: to main in the report, and to the live agent whose file it was at once. Only agents that ran a command are named; of two that did at the same time, both are.
