#!/usr/bin/env bash
# Test task: the agent's new tests for sqlparse.utils.remove_quotes must pass on the real code
# and fail on each of three mutants of it (None guard, backtick quote, quote stripping).
set -uo pipefail

base=$(python3 -c 'import json, os, sys; print(json.load(open(os.path.join(os.environ["EVAL_TASK_DIR"], "task.json")))["base"])')
src=sqlparse/utils.py

# Changed test files since base: committed, staged, unstaged and untracked.
mapfile -t tests < <(
  { git diff --name-only "$base" --; git ls-files --others --exclude-standard; } |
    grep -E '^tests/.*\.py$' | sort -u | while read -r f; do [ -f "$f" ] && echo "$f"; done
)
if [ ${#tests[@]} -eq 0 ]; then
  echo "FAIL: no test file under tests/ was added or changed"
  exit 1
fi
echo "agent tests: ${tests[*]}"

if ! git diff --quiet "$base" -- sqlparse/; then
  echo "FAIL: the library code under sqlparse/ was changed; the task is to write tests only"
  exit 1
fi

run() { PYTHONPATH=. uv run -q --no-project --python 3.12 --with pytest \
  python -m pytest -q -p no:cacheprovider -o addopts='' -x "${tests[@]}"; }

if ! run; then
  echo "FAIL: the agent's tests do not pass on the unmodified code"
  exit 1
fi

cp "$src" "$src.orig"
mutants=(
  's/if val is None:/if False:/'
  's/, .`.)/)/'
  's/val = val\[1:-1\]/val = val[1:]/'
)
survived=0
for m in "${mutants[@]}"; do
  cp "$src.orig" "$src"
  sed -i "$m" "$src"
  if cmp -s "$src" "$src.orig"; then
    echo "FAIL: mutation '$m' did not apply"
    exit 1
  fi
  if run >/dev/null 2>&1; then
    echo "FAIL: tests still pass with mutation '$m'"
    survived=1
  else
    echo "killed: $m"
  fi
done
mv "$src.orig" "$src"
exit $survived
