---
name: hive
description: Run many subagents on one checkout. Use for "use up to N subagents", "teams of", big path-separable work, broad searches.
---
1. Width = number of path-disjoint seams, capped at the N asked (default 6). Doesn't split → one agent.
2. Wave 1 explore (read-only) → wave 2 build → wave 3 assemble. Don't plan wave 3 before wave 1 reports.
3. Brief (every one): WHY · exclusive file set · who holds which paths · findings as file:line+defect+scenario · may drop disproved premises · no git · own tests only, concurrency 1 · stop and report collisions · decide-and-flag or stop-and-report · final message is the report.
4. Dispatch all independent seats in one response. Mix models: strong for hard seats, cheap for bulk.
5. You never edit while the hive runs; route findings to the owning agent with a follow-up. Unowned findings: assign at once.
6. A report saying "still running" isn't done: resume it.
7. Gate once at the end. Then you own git: branch, commit, PR.
