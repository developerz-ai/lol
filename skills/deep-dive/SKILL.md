---
name: deep-dive
description: Sweep a codebase for bugs, risks and rot. Use for "deep dive", "find bugs", "audit", "sweeps", "top to bottom".
---
1. Map the repo (tree, entry points, recent `git log`) and cut it into disjoint areas.
2. Fan out read-only `explore` agents, one per area, bounded output, no builds or test runs. Each finding: severity · file:line · one-sentence defect · concrete failure scenario.
3. Read the reports together: dedupe, find causal chains (does A explain B?), rank prod-confirmed and data-loss first.
4. Verify the top findings yourself before acting (a reproduction or a read of the code path). Drop what the code contradicts.
5. Fix in area-sized PRs, each with its guard. Then sweep again on what's left.
6. Report: found / fixed / deferred with counts, PR table, Next.
