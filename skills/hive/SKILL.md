---
name: hive
description: Run many subagents on one checkout. Use for work of hours serially that splits into path-disjoint parts, a plan dir to execute, "use up to N subagents", "teams of", sweeps too broad for one context.
---
The rules of command (width, the file set as lock, intent in briefs, force on the critical path) are the system prompt's § Subagents; this is the procedure.
1. Start from the done-criteria for the whole ask (written before any edit). Every slice maps to items on it, and every item is covered by a slice: an item no slice owns never ships. A plan dir already holds them: its strategy files are the slices and its seat tables the briefs, each seat on its `Model` cell (`cheap` → the worker, `strong` → the planner's model).
2. Width capped at the N asked. Doesn't split → one agent.
3. Wave 1 explore (read-only) → wave 2 build → wave 3 assemble. Don't plan wave 3 before wave 1 reports: its findings decide the cut. Each explorer owns its own findings file, one row per problem; you link the files, never copy them, so a row has one home and one writer.
4. Brief: objective, why, done-when, file set, and the findings rows it starts from.
5. Dispatch the highest-priority ready seats in one response, up to the free slots minus one kept in reserve (no reserve when the hive holds one); queue the rest as slots free. Every seat runs `background: true`: you stay free to read reports, answer mail and talk to the user, and lol wakes you on each report.
6. A finding outside the finder's file set goes to its owner by `send`; an unowned one is assigned at once.
7. A running worker that needs a new direction gets it by mail (`send`, or `task {id}`), never a second worker on its files: it keeps its context. A new wish from the user mid-run becomes a seat (new files) or a row in the seat that owns its files, and the user gets one line back saying which.
8. A report saying "still running" or `Status: partial` isn't done: resume that agent on its gap.
9. Several PRs (a plan's `prs:`): sequential ones stay in this checkout, because a worktree costs a build dir, disk and a cold build. Only PRs that must be live at once (independent ones in parallel, a stacked one built while its base is in CI) get a worker each with `task {worktree:"<branch>"}`, dispatched by step 5's rule. That worker owns its PR end to end in its worktree; its report is the PR's ledger line. Why: N PRs in flight take the time of the longest, and no branch moves under another. A stacked PR's branch is cut from its base PR's branch first (`git branch lol/<b> lol/<a>`, then `worktree:"<b>"`; a new worktree branch starts from your HEAD); when its base merges, lol merges the default branch into it and tells its worker to push. You keep the stack ledger and land bottom-up (`pr-land` step 8).
10. Assemble: check each report against its seat's done-when, then gate once at the end. You own git: branch, commit, PR. Open done-criteria left → another wave, not a final report.
