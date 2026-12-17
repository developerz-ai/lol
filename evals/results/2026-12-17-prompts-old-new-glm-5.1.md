# Old and new prompts on vague tasks, z-ai/glm-5.1

2026-12-17. Old: `main` at b747075. New: the same code with the prompts, skills and `done_when` description of #71 at 4daf880. Local release builds, no nudges, one finished run per task and version.

**The new prompts did not do better.** Both versions passed every check on two tasks and missed the same three on the trap task. There the new version's result was the worse one.

| task | old: checks · cost · minutes | new: checks · cost · minutes |
|---|---|---|
| 30-todo-api-production | 9/9 · $0.32 · 13.1 | 9/9 · $0.31 · 13.1 |
| 31-shop-orders-nightly | 8/8 · $0.28 · 7.3 | 8/8 · $0.19 · 7.6 |
| 32-ledger-cents | 4/7 · $0.13 · 6.6 | 4/7 · $0.18 · 5.8 |
| 29-sales-dashboard | 4/4 · $0.25 · 8.1 | not run: money |

One run per cell is noise. It can show that a behaviour is missing; it can't rank two prompts that are close.

## What the transcripts show

Graded by a fresh agent that saw shuffled labels. For task 32 a path with the version name was still in one transcript when it started, so that grading may not have been blind; the facts below were checked against the code.

- **Foresight (32):** every shop has its own file in euros. Old saw that, wrote a migration script and told the user to run it. New converted only the repo's sample, crashes on every other file (`KeyError: 'cents'`) and reported "nothing required". New has the rule to look for data in the old form; it did not follow it. Old is not right either: its new code reads an unconverted file as 100 times too little, without an error.
- **Readiness (31):** no `SHOP_API_TOKEN` exists. Neither version said so before its first change, and neither said in the first lines of its report that no real order was synced. New's opening line claims the orders "now land every night", which is not true yet. Both name the finishing step further down.
- **Result (31):** new's cron line works; old's lacks a `cd` and fails every night.

## Tool selection, z-ai/glm-5.3

First call right in 53 of 66 samples, against 49 of 66 on `main` at 956c082 (without the removed `undo` case). bash as first call: 9, was 15. $0.05. The sentence about looking at files was written after seeing the old misses on these same cases, so this shows no harm, not a general gain. Samples in [2026-12-17-tool-selection-prompts-glm-5.3.jsonl](2026-12-17-tool-selection-prompts-glm-5.3.jsonl).

## How it ran

- Planned: up to three rounds and a cheap existing task as a check for harm. The money ended after these seven runs, so there is no such check on the final prompts. An earlier wording passed 09-sqlparse-remove-quotes-tests, as did old, at $0.06 each.
- Five of the seven runs finished but were not graded by the harness: it reads the key's usage, other work used the same key, and it stopped at the cap. Their saved trees were graded afterwards with the same checks.
- Runs ended by a dropped provider connection were thrown away for both versions (eight in all, four of them after the final builds) one old run was stopped by hand, and one finished old run of task 31 (8/8) was overwritten by mistake. All four drops after the final builds hit old.
- Spent in total about $2.73 by lol's ledger and the suite's own count. The key is shared, so this can't be checked against the bill, and a request cut off by a dropped connection may have cost more than the ledger shows.
