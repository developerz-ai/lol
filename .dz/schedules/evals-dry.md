# Weekly brief: evals-dry

Every Wednesday. Keep the evals honest and cheap: the free suites run every week, a paid run only within the cap below. The `evals-and-ab` skill (`.claude/skills/evals-and-ab/SKILL.md`) has the commands and rules.

## Rows

- `dry-suite-broken`: a dry suite, the judge dry run or the harness's own tests fail: the suite gets fixed, never loosened.
- `paid-run-due`: `prompts/`, `skills/`, the judge or the tool surface changed on main since the last paid run and the month's cap has room for one capped run.

## Run (free)
1. `evals/run.sh validate`, `heavy evals/run.sh run --dry-run`, `evals/run.sh tools --dry-run`.
2. The judge suite with the scripted judge: `evals/run.sh judge --dry-run --lol <a release build of main>`.
3. The harness's own tests: `python3 -m unittest discover -s evals/tests`.

A dry run that fails is a broken suite: fix it in a PR (the scorer, a task, a fixture), never by loosening what it checks.

## Paid run, only within the cap
- **Monthly cap: $10 of model spend, at most $2 per run.** `--budget month` holds it: the run gets what the month has left in `evals/results/budget.jsonl`, never more than $2, a spent month refuses it, and its cost is written into a row of its own. Always pass it: a run without it is counted nowhere, and the cap does not bite.
- Run a paid suite only when `prompts/`, `skills/`, the judge or the tool surface changed on main since the last paid run, and only the suite that change affects. `--max-cost <usd>` beside `--budget month` lowers the cap of one run.
- Merge the PR of an earlier paid run first, if it is still open: the code counts the rows it finds, and main does not have that one yet.

```bash
evals/run.sh budget    # its first line: what this month has cost, and what is left
evals/run.sh tools --model <ref> --budget month --out evals/results/<date>-tool-selection-<model>.md
evals/run.sh judge --lol <lol> --model <ref> --budget month --out evals/results/<date>-judge-<model>.jsonl
heavy evals/run.sh run lol --tasks <ids> --model <ref> --budget month --billing openrouter --out evals/results/<date>-<what>-<model>.jsonl
```

- Results go to `evals/results/<date>-<suite>-<model>.{jsonl,md}`, committed in one PR with the ledger's row. The harness's own tests fail while a `.jsonl` there is the `run` of no row.
- The ledger only grows. A run adds a row with `"usd": null` before its first call and one of the same `id` with its cost at the end; the last row of an id counts. The `null` stands when the run was cut off in a call (the judge suite writes the most that call can cost instead) or killed outright (SIGKILL, a power cut), and it refuses every run of that month: a zero or a guess would let the cap be passed.
- To write a cost in, copy the last row of that `id` to the end of the file, with what it cost in `usd` (its `note` says at least how much, where it has one), or the most it can have cost, and say so in the `note`.

## May change
- `evals/results/**`, in `evals/results/budget.jsonl` only by adding `spend` rows; a fix to a broken dry suite under `evals/`.
- Never: `prompts/`, `skills/`, `src/`, a task's gold answer to make a run pass, the cap (the ledger's `allocate` rows).

## Report
Each suite's dry result, whether a paid run was due and why, its cost and verdict against the previous result, and the month's spend so far against the cap (the first line of `evals/run.sh budget`).
