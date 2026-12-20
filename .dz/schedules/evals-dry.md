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
- **Monthly cap: $10 of model spend, at most $2 per run**, counted in `evals/results/budget.jsonl` (one line per run: date, suite, model, cap, spent). Read the month's total first; nothing starts once the total plus the run's `--max-cost` would pass $10.
- Run a paid suite only when `prompts/`, `skills/`, the judge or the tool surface changed on main since the last paid run, and only the suite that change affects. Always `--max-cost`.
- Results go to `evals/results/<date>-<suite>-<model>.{jsonl,md}`, committed in one PR with the budget line.

## May change
- `evals/results/**` and `evals/results/budget.jsonl`; a fix to a broken dry suite under `evals/`.
- Never: `prompts/`, `skills/`, `src/`, a task's gold answer to make a run pass, the cap.

## Report
Each suite's dry result, whether a paid run was due and why, its cost and verdict against the previous result, and the month's spend so far against the cap.
