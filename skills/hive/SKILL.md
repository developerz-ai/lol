---
name: hive
description: Run many subagents on one checkout for a big task. Use for a big or vague ask ("add auth", "clean up this repo"), "use up to N subagents", "teams of", path-separable work, broad searches.
---
1. Start from the done-criteria for the whole ask (written before any edit). Every slice maps to items on it, and every item is covered by a slice: an item no slice owns never ships.
2. Width = number of path-disjoint seams, capped at the N asked (default: lol sizes it to the machine's cores and heavy slots). Doesn't split → one agent; coordination costs more than it saves.
3. Wave 1 explore (read-only) → wave 2 build → wave 3 assemble. Don't plan wave 3 before wave 1 reports: its findings decide the cut.
4. Brief (every one): WHY · the slice's own done-criteria · exclusive file set · who holds which paths · findings as file:line+defect+scenario · may drop disproved premises · no git (a worktree worker: only inside its worktree) · own tests only, concurrency 1 · stop and report collisions · decide-and-flag or stop-and-report · final message is the report.
5. Dispatch the highest-priority ready seats in one response, up to the free slots minus one kept in reserve for the surprise; queue the rest as slots free, none left undispatched. Mix models: strong for hard seats, cheap for bulk.
6. You never edit while the hive runs: a coordinator edit is an unowned write that collides. Route findings to the owning agent with a follow-up; assign unowned findings at once.
7. A report saying "still running" or `Status: partial` isn't done: resume that agent on its gap.
8. Several PRs (a plan's `prs:`): sequential ones stay in this checkout, because a worktree costs a build dir, disk and a cold build. Only PRs that must be live at once (independent ones in parallel, a stacked one built while its base is in CI) get a worker each with `task {worktree:"<branch>"}`, all in one response. That worker owns its PR end to end in its worktree; its report is the PR's ledger line. Why: N PRs in flight take the time of the longest, and no branch moves under another. A stacked PR's branch is cut from its base PR's branch first (`git branch lol/<b> lol/<a>`, then `worktree:"<b>"`; a new worktree branch starts from your HEAD); when its base merges, lol merges the default branch into it and tells its worker to push. You keep the stack ledger and land bottom-up (`pr-land` step 8).
9. Assemble: check each report against its slice criteria, then gate once at the end. You own git: branch, commit, PR. Open done-criteria left → another wave, not a final report.
