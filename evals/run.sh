#!/usr/bin/env bash
# The eval runner: lol vs Claude Code + /goal on the tasks in evals/tasks/. See evals/harness.py.
#   evals/run.sh validate                          task files well-formed (no network)
#   heavy evals/run.sh run --dry-run               gold passes, null fails, per task (no model)
#   heavy evals/run.sh run lol --max-cost 5        paid: the owner's call
#   evals/run.sh report <results.jsonl>… --out evals/results/<date>.md
set -euo pipefail
cd "$(dirname "$0")/.."
exec python3 -I evals/harness.py "$@"
