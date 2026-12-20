# 03 — Agent loop

## The loop
```
prompt → [system + project context + history] → model (stream)
       → tool calls (parallel when independent) → results → model → … → end_turn
       → /feature only: judge "is the goal met?" → no → continue with the judge's gap list
```
No modes. No approval step. Tool calls run from the complete reply, the moment it is parsed: a cut reply runs none of them (§ Errors).

## Tools (built in, the whole set)
| Tool | Semantics |
|---|---|
| `bash` | run a command; cwd persists; killed only after 2 min of silence, auto-backgrounded at 10 min instead of killed; `background: true` returns a task id; output head+tail, full log under `./tmp/lol/` ([15 § 3](15-contracts.md)) |
| `read` | file with line numbers; offset/limit; images and PDFs; `diff: "base..head"`: the files a range of commits changed, most churn first, or with `path` its hunks |
| `edit` | `edits[]` of `old → new` (`regex` for a pattern with `$1`), atomic per file; `paths` (a glob) applies them to every matching file, all or nothing ([decision 013](../decisions/013-multi-file-edit.md)); `dry_run` counts and writes nothing; exact match first, then quote/whitespace-tolerant; line endings kept; a miss returns the nearest numbered lines or "already applied" |
| `write` | create/overwrite a file |
| `grep` | ripgrep semantics (embedded or shells to `rg`), `glob` filter, `-C` context; `def` / `refs`: where a symbol is defined, where it is used |
| `glob` | path patterns, mtime-sorted |
| `task` | spawn a subagent: `{role, prompt, files_owned, model?, topic?, worktree?}` → its final report ([05](05-subagents.md)); only main spawns |
| `todo` | the run's visible checklist (in memory + session row; never a file in the repo). Work for several PRs is grouped by PR, dependencies first: a group is a whole capability with its tests, an item a slice of behaviour with its tests, never one file and never "verify everything" (done-when does that). A small task stays a flat list |
| `web` | read-only: many URLs in parallel (real-browser headers + cookies, main content → markdown, optional `question` filter) or many search queries (DuckDuckGo by default, no key; SearXNG / Brave / Tavily / Exa / Jina / provider search optional) ([15 § 3a](15-contracts.md)) |
| `pr` · `pr_write` | the PR loop via `gh`, split by effect: `pr` reads (status, threads, logs, wait in the background), `pr_write` acts (create, reply + resolve, merge on a fresh green) ([15 § 3b](15-contracts.md)) |
| `skill` | load a skill body by name ([08](08-prompts-and-skills.md)) |
| `batch` | up to 10 other tool calls in one: for a model that sends one call per reply, where every extra reply resends the whole context. The loop opens it into those calls, which run exactly as if sent side by side (reads together, the rest in order, every guard, cap and record per call); one labelled result per call in the batch's result ([15 § 3](15-contracts.md)) |

MCP servers from `.mcp.json` (and other agents' MCP configs, [08](08-prompts-and-skills.md)) are reached through one constant gateway tool (`mcp`: list → describe → call, fetch for large results), offered only when a server is configured, so a connected server never grows the tool block ([15 § 9](15-contracts.md)). That's the plugin system; there is no other. The whole surface is measured and budgeted ([15 § 3c](15-contracts.md), [decision 009](../decisions/009-few-parameterized-tools.md)).

**Edit format: exact-string replace.** Every leading agent converged on it or on apply_patch; replace is the one weaker models get right most often and fails loudly when stale. `write` for new files.

## Context assembly (every turn, cached prefix first)
1. lol system prompt (`prompts/system.md`) — static, cache-friendly.
2. Environment: cwd, a 2-level directory listing (from `git ls-files`, so ignore rules hold; every top-level name first, then one entry per dir per round), git branch + status summary, OS, date, model id, the live staff (which model does which role).
3. Project instructions from every agent ecosystem found (Claude Code, Codex, opencode, pi, Gemini, Qwen, Crush, Cursor, Copilot, Windsurf, Cline/Roo, Aider, Kiro, Junie), git root → cwd, deduped, 32 KB budget; subdirectory files load lazily when a tool touches that dir ([08](08-prompts-and-skills.md) § Auto-detect).
4. Skill index: name + one-line description only ([08](08-prompts-and-skills.md)).
5. History, compacted when over the threshold.

## Compaction
- Trigger depends on the window: **> 500k tokens → at 60 %** (long-context models get slow and blurry past that); **≤ 500k → only when full**, when the next request would not fit (window − max output − 5 % margin). The window is the model's own, for subagents too; a context-overflow error teaches the real one, and that request is compacted and sent again once. `/autocompact 60%` sets your own threshold (persisted in `lol.db`, applies to every model), `/autocompact auto` restores this rule, `/autocompact off` disables it: a full context then stops the request with `context full; /compact or /autocompact on`. `/compact` compacts now. Elision of old tool output first, then the `compact` role writes a structured summary: goal (verbatim, secrets redacted), inferred scope + assumptions, slice status, decisions + why, files touched, what works (with proof), what failed (with reason), next step. It covers every `status.yml` field in [04](04-commands.md) on purpose, plus the scope, assumptions and slice detail a plan dir keeps in its other files.
- The user's lines typed mid-run are pinned above the goal and shown to the judge; elision keeps them. Early elision of superseded reads happens only when the cache is cold (the first request, a gap past 5 min, a model switch) or a compaction is due. The summary on the agent's own model sends its tools, system and session, so it reads the agent's cache. After an elision the provider's last token count stays the base, less the bytes taken out.
- **Compaction never ends a run.** A summary cut at the output limit is asked again once, shorter; a history too big for one summary is summarised in parts, then merged; a compaction that still fails falls back to the pins and the newest messages. The previous summary is part of what the next one summarises, so nothing it held is lost.
- Tool outputs older than 10 turns are elided first (cheap, no model call); summary second. A `read` that a later read of the same range supersedes, or a later edit made stale, is elided early, in batches, when the cache is cold anyway (above). A history still above 60 % of the threshold after a compaction is elided harder, so the next turn does not compact again at once.
- **A hand-over at every merge.** When one of the run's PRs merges, the run compacts at the next step boundary (from 50k tokens): the merged PR becomes its ledger line, and the plan is read again.
- **Once more when a plan becomes a build.** A run that plans and then builds (a bigger goal, `/goal`, an idea) compacts when its plan has landed and before the first slice, so the build does not carry, and pay for, the whole planning conversation. lol sees the moment in what the run did: it wrote a new plan under `docs/plans/`, changed no code since, and the plan's PR merged, or git has it committed (with a remote: pushed, on the default branch). The plan is the memory: the summary points to it and tells the model to read it again from the default branch, next to the goal, done-when, gaps, todo list and what still works in the background. The last exchange stays word for word, so a line you queued is never lost. Only from 50k tokens ([15 § 11](15-contracts.md) has the numbers), once per run, also across a resume. `/autocompact off` turns it off too. When it fails or Esc ends it, the run goes on with its full history. `/planx`, which ends with the plan, and `/feature`, which is given one, never do it.
- The goal, the done-when list, the judge's last gaps and the todo list (as the `todo` tool shows it: by PR, each item's status, why it was dropped, what it still waits for; a finished PR is one line) are put back word for word after every compaction, with the run's plan dir and its `status.yml` (read again at each compaction), a per-directory diffstat since the run started, and one ledger line per PR of the run, so the run never forgets what "done" means, however many there are. A subagent keeps the task it was given. A new goal starts with an empty todo list.

## Never stops early: the judge
**What the user types mid-run is part of the goal**, not chat: each line is pinned (it survives every compaction), shown to the judge beside the goal, and where it differs from the goal it wins: an addition is one more item to prove, a ban or a scope cut removes what it names, and is no gap. Each one is answered in a line.
When the model ends its turn inside `/feature` (or `-p`), lol asks the `judge` role, with the goal, the done-when, and a diff + gate summary: **met / not met + gaps**. A judge reply that is cut or fails is asked again, 5 times, with a backoff doubling from 2 s; its room is what the model's limits leave, at most 8,192 tokens. Still nothing: the run ends deferred, never failed. Not met → the gaps become the next user message, automatically. Exits only on: met · a hard stop (payment, a credential lol can't find) · **ladder exhausted**: no progress is not a stop, it climbs an escalation ladder (below) · user Esc. This is Claude Code's `/goal`, built in.

**Never gives up: the escalation ladder.** Each judge round in which the agent tried something and got no further climbs one rung, injected as the next user turn:
1. change approach: restate, list assumptions, test the weakest, new route;
2. go deeper: minimal repro, bisect, read the dependency's source and issues, web search the exact error, instrument;
3. widen: parallel explorers on competing hypotheses; the stuck piece goes to the strongest model in the profile, of another family when one is served (with auto staff on, within its spending limit: [04](04-commands.md) § Auto staff);
4. route around: another library/design that meets the same done-when.
A round that brought no new fact at all (the same evidence hash: no new call or result, no background work that ended, no change) climbs nothing: the same gap would be asked again, at the same price, so the run ends there with `Not proven: <the open gaps>`.
Progress at any rung resets the ladder. When rung 4 also makes no progress, the stuck piece is run once more on the staff's strongest model; only if that fails too does the thread stop, reported as `Deferred: <what was tried, what each proved, best hypothesis>`; other threads keep going.
**Watchdog.** An open done-when item that has taken more than 3× the run's median wall time or spend per closed item (from 2 closed items on) climbs a rung, whatever the judge sees, and again at each doubling.

**No default caps** on turns, tool calls, tokens or cost: caps cut runs off mid-work and leave partial output (owner ruling: value over tokens). `--max-cost` / `--max-turns` exist for scripts that want them; they are off unless passed.

## Waiting without burning
- `bash background` + `until`: the agent never polls with `sleep` loops; `bash {until: <regex>}` returns as soon as the command prints a matching line (a server's "ready"), the command going on in the background; lol wakes it when a background task exits ([decision 019](../decisions/019-until-on-bash.md)).
- Long CI/PR waits: `gh run watch`-style blocking calls in background, one wake on completion.
- **What holds a run.** A background subagent always does (it may be mid-edit), and a `pr` wait, which ends by itself, until the agent writes its final report: no judge call, nothing spent until their news arrives as the next user turn. With a background command still at work when the turn ends, the judge decides: the goal needs its result (a test run, a build) → lol waits, at no cost, at most 10 minutes, and the news is the next turn; it does not (a server) → the run ends, however the last message is worded. It is asked once per stop: while lol waits, nothing is spent. A fourth wait in a row without progress (a server started again and again), or a seventh since the evidence last moved, counts as any other `not_met`. Before a run would end as not proven, lol waits for the commands it started, unless the judge said that it needs nothing from them; at most three times, and at most 10 minutes each: a server that keeps printing never reports. In an unjudged run a command holds it until the final report.
- **`lol -p` takes what it started with it.** A command that still runs when the run is over is stopped, and the report names it: `Stopped: npm start. It was still running, and it ends with lol.` In the REPL it goes on.
- **The report's form** is never a reason to go on. In the report that `-p` prints and `--json` ends with, lol adds a missing section itself, as `Next: not stated`; asked for it, models start working again on a task that is done. A claim without proof is the judge's to send back, and only that. `Changed` and `Verified` make a text the report, however it is laid out.
- After a run has ended, what still reports (a server that died, a `pr` wait) wakes main for one unjudged turn. Nothing wakes main after an Esc, whatever it stopped; the next line brings the news.

## Errors
- Tool error → returned to the model verbatim (exit code, stderr tail). It fixes and retries; lol never retries a tool by itself.
- Provider error → retry with backoff on 429/5xx (respecting `retry-after`), then, for a role that runs on an automatic pick, main takes over ([04](04-commands.md) § Auto staff); else the ref's fallbacks, in order ([decision 016](../decisions/016-provider-failover-words.md), [02](02-providers-and-profiles.md) § Mixing); then wait until the provider is back: an outage is a pause, not the end of a run. What waiting can't cure (a refused key, a 400, an unknown model, no credit) stops with the reason. Rules and gaps: [15 § 2](15-contracts.md).
- Reply cut off halfway → the same request again. None of its tool calls has run: they run only from a complete reply.
- Reply that hit `max_tokens` without a tool call → "Continue exactly where it stopped", up to 2 times in a row; a third cut ends the turn with the reason.
- Malformed tool call → repaired when unambiguous (`"20"`→20, stringified JSON, tool-name aliases); else an error that teaches the fix, ending `Try: <tool> <a valid call>`, never the schema dump; 3 in a row → the role's next model.
- Doom-loop guard, graded: the 3rd identical call (same tool, same canonical args, nothing changed in between) gets a reminder on its result; the 8th is refused with "change approach" ([escalation ladder](#never-stops-early-the-judge) rung 1). The count starts over when any agent edits a file, HEAD moves, the user writes, or the history was compacted: an orchestrator that runs the same check after each worker is not in a loop.

## Limits
An unjudged run whose agent started a command that never ends, and ended its turn without the report, waits as long as the command prints something (a silent one is killed after 2 min). Esc or a typed line ends the wait.
The judge costs one small call per turn-end in `/feature`; that is the price of not stopping. A wrong "met" is possible; the gate run by the agent is the backstop, and the final report lists the commands so the user can rerun them.
