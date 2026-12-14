#!/usr/bin/env bash
# Test task: the agent's new OptionParser#load tests must pass on the real code and fail on
# each of three mutants of it (one search location dropped or renamed per mutant).
set -uo pipefail

base=$(python3 -c 'import json, os; print(json.load(open(os.path.join(os.environ["EVAL_TASK_DIR"], "task.json")))["base"])')
src=lib/optparse.rb

# Changed test files since base: committed, staged, unstaged and untracked.
mapfile -t tests < <(
  { git diff --name-only "$base" --; git ls-files --others --exclude-standard; } |
    grep -E '^test/(.*/)?test_[^/]*\.rb$' | sort -u | while read -r f; do [ -f "$f" ] && echo "$f"; done
)
if [ ${#tests[@]} -eq 0 ]; then
  echo "FAIL: no test file under test/ was added or changed"
  exit 1
fi
echo "agent tests: ${tests[*]}"

if ! git diff --quiet "$base" -- lib/; then
  echo "FAIL: the library code under lib/ was changed; the task is to write tests only"
  exit 1
fi

# One process loads every changed file; test-unit runs them all at exit.
run() { ruby -Ilib -Itest/lib -e 'files = ARGV.dup; ARGV.clear; files.each { |f| require File.expand_path(f) }' "${tests[@]}"; }

if ! run; then
  echo "FAIL: the agent's tests do not pass on the unmodified code"
  exit 1
fi

cp "$src" "$src.orig"
mutants=(
  "/^ *'~\/\.config',\$/d"
  "/ENV\['XDG_CONFIG_DIRS'\]/d"
  "s/'~\/\.options'/'~\/.opts'/"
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
