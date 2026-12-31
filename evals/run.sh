#!/usr/bin/env bash
# The eval runner. Task suite (evals/harness.py): lol vs Claude Code + /goal on evals/tasks/.
# Tool-selection suite (evals/tool_selection.py): the first tool call for a goal in plain words.
#   evals/run.sh validate                          task files well-formed (no network)
#   heavy evals/run.sh run --dry-run               gold passes, null fails, per task (no model)
#   heavy evals/run.sh run lol --max-cost 5 --billing openrouter
#                                                  paid, on OPENROUTER_API_KEY: the owner's call
#                                                  (--billing ledger when others spend from that key)
#   evals/run.sh report <results.jsonl>… --out evals/results/<date>.md
#   evals/run.sh budget                            what this month has cost, and what each eval pool has
#                                                  left (results/budget.jsonl)
#   … --budget month                               any paid run: its cap from this month's pool ($10, at
#                                                  most $2 a run), its cost written back there
#   heavy evals/run.sh run <lol|claude> --tasks @evals/m7.txt --budget m7 --max-cost 10 --billing openrouter --model <m>
#                                                  M7: lol against Claude Code, same setup, $10 an arm (evals/m7.md)
#   heavy evals/run.sh run lol --tasks 41-big-rename,… --budget big --forge-owner <org> …
#                                                  the big-task track: scratch GitHub repos, PRs graded; the
#                                                  agent gets $LOL_EVAL_FORGE_TOKEN, a fine-grained PAT on <org>
#   evals/run.sh tools --dry-run                   cases match the real surface; scorer discriminates
#   evals/run.sh tools --model <ref> --budget month --out evals/results/<date>-<what>.md
#                                                  paid: first-call accuracy over OpenRouter
# Judge suite (evals/judge.py): does lol's judge accept right answers and reject false claims?
#   evals/run.sh judge --dry-run --lol <lol>       scripted judge: oracle all right, contrarian none (no model)
#   evals/run.sh judge --lol <lol> --budget month --out evals/results/<date>-<what>.jsonl
#                                                  paid: the real judge model over OpenRouter, after every
#                                                  change to the judge or the prompts it reads
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-} == judge ]]; then
  shift
  exec python3 -I evals/judge.py "$@"
fi
if [[ ${1:-} == tools ]]; then
  shift
  exec python3 -I evals/tool_selection.py "$@"
fi
exec python3 -I evals/harness.py "$@"
