# 104 — v1.3: right the first time, and always within reach

**Goal (owner, 2026-12-21, still open):** "the best coding CLI, all areas, focused on output". v1.2 made the report true; v1.3 closes the known gaps that still cost a run a round, or a user their patience.

**Context.** v1.2.1 is out. Each row below is an item of [`docs/idea/00-thesis.md` § Limits](../../../../../idea/00-thesis.md#limits) or a `next_step` of [plan 103](../../21/103-v1-2-output/overview.md). A row is closed by a test that was seen red, or stays in § Limits with what was learned.

## Rows
| Seat | What it closes | Files |
|---|---|---|
| judge | a run is held to the user's words, not to an item the agent added; a big finished change is taken as finished; the two harms it lets through (3 of 10 each); `judge.md` shorter | `prompts/judge.md`, `src/lol/agent/judge.*`, `evals/` |
| trash | `.claude/worktrees/.trash/` empties itself of what can be made again, never of an only copy | `src/lol/app/worktree*` |
| router | fallbacks are looked up when first needed; a primary that is skipped says so | `src/lol/provider/{router,fuel,catalog}.*`, `src/lol/app/model_hub.*` |
| live | the Responses API through a router, Kimi and MiniMax, on real servers for the first time | `src/lol/provider/` dialects, quirks, errors |
| ui | the status line under the closed Tab menu; rows after a resize | `src/lol/ui/`, `vcpkg-ports/isocline/` |
| reach | main hears a typed line while one agent works in the foreground; cut replies | `src/lol/agent/{subagents,loop,run}.*` |
| facts | a check is current only when the tree is the one it ran on, however it was changed | `src/lol/app/{tool_facts,run_facts,gate_baseline,unfinished}.*` |
| json | `usage` events add up to the run's cost; a stopped headless run reaches a script | `src/lol/app/{headless,observers}.*`, `docs/guide/` |
| dev | GCC's verdict before the push, tidy legs of one length, no root-owned build output | `scripts/`, `bin/`, `ci/`, `.github/` |
| tools | the model knows whether PRs work here; a tool that is not offered does not run; a silent command that works is not stopped | `src/lol/tools/`, `src/lol/agent/context.*`, `prompts/system.md` |
| resume | a run stopped and taken up again is reported whole | `src/lol/app/{session_record,unfinished,so_far}.*`, `src/lol/store/usage.*` |
| dogfood | v1.2.1 and this branch on real asks, on cheap models | `findings/dogfood.md` |

Then, on the combined tree: a review against the spec, a hunt for memory errors and races, and the budgets.

## Decisions
- **One big PR.** The file sets are disjoint; one CI round and one review serve them all.
- **No new command, flag or config key.** The trash empties by itself or not at all.
- **Unknown beats guessed.** Where a shell line hides what it does, the report says less, never more.
- **Paid runs:** judge at most $4, live at most $3, dogfood at most $6, all on cheap models.

## Done when
- Every row is closed or its limit restated with a number.
- `heavy bin/check` green on the combined tree, CI green, every review thread answered, the PR merged.
- v1.3.0 released, and `lol update` from 1.2.1 lands on it.
