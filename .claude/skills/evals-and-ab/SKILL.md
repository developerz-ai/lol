---
name: evals-and-ab
description: "Use when a change to prompts/, skills/, the judge, the tool surface or the model defaults needs proof that lol got better, not worse: free dry runs, capped paid ones."
---

# Evals and A/B runs

`evals/run.sh` is the entry point; its header lists every suite.

| Suite | Free (no model) | Paid (a key, capped) |
|---|---|---|
| tasks: lol on `evals/tasks/` | `evals/run.sh validate`, `heavy evals/run.sh run --dry-run` (gold passes, null fails) | `heavy evals/run.sh run lol --tasks <ids> --model <ref> --budget month --billing openrouter --out evals/results/<date>-<what>.jsonl` |
| tool selection: the first tool call for a goal | `evals/run.sh tools --dry-run` | `evals/run.sh tools --model <ref> --budget month --out evals/results/<date>-<what>.md` |
| judge: accepts right answers, rejects false claims | `evals/run.sh judge --dry-run --lol <lol>` | `evals/run.sh judge --lol <lol> --model <ref> --budget month --out evals/results/<date>-<what>.jsonl` |
| early: what a try does before its first change | (unit tests below) | `python3 -I evals/early.py … --budget month --out evals/results/<date>-<what>.jsonl` |
| M7: lol against Claude Code, same tasks, model and caps ([`evals/m7.md`](../../../evals/m7.md)) | `evals/run.sh budget` (what each pool has left, from `evals/results/budget.jsonl`) | `heavy evals/run.sh run <lol\|claude> --tasks @evals/m7.txt --budget m7 --max-cost 10 --billing openrouter --model <ref>` (at most $10 an arm, so the second is never starved) |
| big-task track: tasks 41–43 (a 2k-file rename, a 10k-line migration, a stacked two-PR program), lol only | the dry run above covers their gold and null answers | `heavy evals/run.sh run lol --tasks 41-big-rename,42-big-api-migration,43-big-two-pr-program --budget big --billing openrouter --model <ref> --forge-owner <scratch org>` with `LOL_EVAL_FORGE_TOKEN` set: scratch GitHub repos the harness creates and deletes; the agent gets only that token, a fine-grained personal access token whose resource owner is the scratch org (the run refuses any other kind, or one that sees a repo outside the org) |

The harness's own tests are free and run in the gate's `bench` stage: `python3 -m unittest discover -s evals/tests`.

## Rules
1. **Dry first.** Every change to a suite, a task or a scorer passes its dry run before a cent is spent: a scorer that cannot tell the gold answer from the null one measures nothing.
2. **Paid runs are capped before they start, by the ledger** (`evals/results/budget.jsonl`): `--budget <pool>` takes the cap from what the pool has left and writes the run's cost into a row of its own, so many runs cannot add up past it by more than the last call of an agent, which stops only behind the call that reaches its cap.
   - `--budget month`: this month's pool, $10 a month and at most $2 a run, for a run no plan set money aside for. A plan's pool (`--budget m7`) is counted by itself.
   - `evals/run.sh budget` shows what this month has cost (its first line) and what each pool has left.
   - `--max-cost` beside it only lowers the cap. Alone it is counted nowhere: add the run's `spend` row by hand, its `run` the raw result file, or the harness's tests fail.
   - The ledger only grows: a run adds a row with `null` before its first call and one of the same `id` with its cost at the end, and the last row of an id counts. A run that was cut off in a call leaves the `null` standing (the judge suite writes the most that call can cost), and the pool refuses runs: a zero would offer that money again. To write the cost in, copy the last row of that id to the end of the file with the cost in it.
   - No call goes out that may cost more than is left (tools, judge). An agent (tasks, early) stops only after the call that reaches its cap, and a task run stops after an agent that was killed in a call: that one may have spent the rest.
   - A run that needs more gets a pool of its own, an `allocate` row the plan or the owner sets: a run never raises its own cap.
   - `--billing openrouter` counts all that the key is charged, so on a key others use too, their spend as well. What to do there, by suite:
     - tasks with `run lol` (also the big-task track): `--billing ledger`, lol's own ledger. A capped run needs one of the two.
     - tasks with `run claude` (M7): only `openrouter` works, so give it a key nobody else uses.
     - tools: leave `--billing` out (`openrouter` is all it takes): it counts what each reply says it cost.
     - judge, early: they have no `--billing` and count their own calls.
3. **An A/B changes one thing.** Same tasks, model, caps and tries on both arms; the result names the commit of each arm.
4. **Results are committed:** `evals/results/<date>-<suite>-<what>.jsonl` (raw) and `.md` (the report: arms, n, pass rate, cost, steps, the verdict in one line), in one PR with the run's row in the ledger. A report without its raw file is not evidence. No run writes over a result: tools, judge and `report` refuse an `--out` that is there (the empty `.jsonl` of a run that was refused can be used again). The tasks and early add their rows to it (the tasks left, the other arm), one run at a time.
5. **No claim without a result.** README, the guide and PR bodies cite the `evals/results/` file for any "better", "cheaper" or "faster".
6. Never put a key, a private repo or a person in a task, a fixture or a result: the repo is public.
