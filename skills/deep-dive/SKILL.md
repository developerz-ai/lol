---
name: deep-dive
description: Sweep a codebase for bugs, risks and rot. Use for "deep dive", "find bugs", "audit", "top to bottom".
---
1. Map the repo (tree, entry points, recent `git log`, open issues) and cut it into disjoint areas. Each area gets its own findings file: `<plan dir>/findings/<area>.md` when a plan follows (the usual case), else under the scratch dir. Why: a finding is written once, by the agent that found it, and the plan links it instead of copying it.
2. **Hunt**: one `worker` per area, `background: true`, owning only its findings file. The strongest model where bugs are subtle (concurrency, parsers, protocols, money), a cheaper one for bulk. Builds and small repros are allowed, in the scratch dir: a row the hunter made fail outranks one it reasoned out. Each row: ID · severity (P0 data loss or crash in normal use … P3 polish) · `file:line` · defect · failure scenario (inputs → wrong outcome) · fix hint. Its report is a few lines: counts by severity and the worst row. Why: the rows live in the file, so your context stays on the whole map.
3. Tell the user each report as it lands, in one line (area, counts, the worst row): they can redirect a sweep while it runs.
4. **Disprove**: fresh agents, not the hunters, each taking over a set of finished files, told to refute every P0 and P1 row through the real program (the binary, the endpoint, the page), not by rereading. A refuted row is struck in place: `~~row~~ struck: <what the run showed>`. Why: a hunter believes its own rows; a skeptic with the real program drops the ones the code contradicts before anyone builds on them.
5. **Gaps**: one agent reads the map and every findings file for what no report covered: the areas between areas (contracts, shared state, error paths that cross a boundary), the flows no hunter ran. It writes `findings/gaps.md`.
6. Read the files together: does row A explain row B? Rank what happens in normal use and what loses data first. Then fix: a plan (`/planx` with the findings dir) when it spans PRs, else area-sized PRs, each with the guard for its defect class. The fixes get step 4 too.
7. Report: found / struck / fixed / deferred with counts, the PR table, Next.
