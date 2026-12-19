---
name: evals-and-ab
description: "Use when a change to prompts/, skills/, the judge, the tool surface or the model defaults needs proof that lol got better, not worse: dry runs are free, paid runs are capped, results go under evals/results/."
---

# Evals and A/B runs

`evals/run.sh` is the entry point; its header lists every suite.

| Suite | Free (no model) | Paid (a key, capped) |
|---|---|---|
| tasks: lol on `evals/tasks/` | `evals/run.sh validate`, `heavy evals/run.sh run --dry-run` (gold passes, null fails) | `heavy evals/run.sh run lol --max-cost <usd> --billing openrouter` |
| tool selection: the first tool call for a goal | `evals/run.sh tools --dry-run` | `evals/run.sh tools --model <ref> --max-cost <usd>` |
| judge: accepts right answers, rejects false claims | `evals/run.sh judge --dry-run --lol <lol>` | `evals/run.sh judge --lol <lol> --max-cost <usd>` |
| early: what a try does before its first change | (unit tests below) | `python3 -I evals/early.py … --max-cost <usd>` |
| M7: lol against Claude Code, same tasks, model and caps ([`evals/m7.md`](../../../evals/m7.md)) | `evals/run.sh budget` (what each pool has left, from `evals/results/budget.jsonl`) | `heavy evals/run.sh run <lol\|claude> --tasks @evals/m7.txt --budget m7 --max-cost 10 --billing openrouter --model <ref>` (at most $10 an arm, so the second is never starved) |
| big-task track: tasks 41–43 (a 2k-file rename, a 10k-line migration, a stacked two-PR program), lol only | the dry run above covers their gold and null answers | `heavy evals/run.sh run lol --tasks 41-big-rename,42-big-api-migration,43-big-two-pr-program --budget big --billing openrouter --model <ref> --forge-owner <scratch org>` with `LOL_EVAL_FORGE_TOKEN` set: scratch GitHub repos the harness creates and deletes; the agent gets only that token, a fine-grained personal access token whose resource owner is the scratch org (the run refuses any other kind, or one that sees a repo outside the org) |

The harness's own tests are free and run in the gate's `bench` stage: `python3 -m unittest discover -s evals/tests`.

## Rules
1. **Dry first.** Every change to a suite, a task or a scorer passes its dry run before a cent is spent: a scorer that cannot tell the gold answer from the null one measures nothing.
2. **Paid runs are capped before they start.** Always `--max-cost`, or `--budget <pool>` for a pool the plan set (`evals/run.sh budget` shows what is left); the cap comes from the budget the plan or the owner set, never from what feels enough. A run never raises its own cap. A shared key counts other people's spend: use `--billing ledger` there.
3. **An A/B changes one thing.** Same tasks, model, caps and tries on both arms; the result names the commit of each arm.
4. **Results are committed:** `evals/results/<date>-<suite>-<what>.jsonl` (raw) and `.md` (the report: arms, n, pass rate, cost, steps, the verdict in one line). A report without its raw file is not evidence.
5. **No claim without a result.** README, the guide and PR bodies cite the `evals/results/` file for any "better", "cheaper" or "faster".
6. Never put a key, a private repo or a person in a task, a fixture or a result: the repo is public.
