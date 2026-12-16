#!/usr/bin/env bash
# The eval runner. Task suite (evals/harness.py): lol vs Claude Code + /goal on evals/tasks/.
# Tool-selection suite (evals/tool_selection.py): the first tool call for a goal in plain words.
#   evals/run.sh validate                          task files well-formed (no network)
#   heavy evals/run.sh run --dry-run               gold passes, null fails, per task (no model)
#   heavy evals/run.sh run lol --max-cost 5 --billing openrouter
#                                                  paid, on OPENROUTER_API_KEY: the owner's call
#                                                  (--billing ledger when others spend from that key)
#   evals/run.sh report <results.jsonl>… --out evals/results/<date>.md
#   evals/run.sh tools --dry-run                   cases match the real surface; scorer discriminates
#   evals/run.sh tools --model <ref> --max-cost 1  paid: first-call accuracy over OpenRouter
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-} == tools ]]; then
  shift
  exec python3 -I evals/tool_selection.py "$@"
fi
exec python3 -I evals/harness.py "$@"
