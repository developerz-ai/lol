#!/usr/bin/env bash
# Test task: the agent's new OptionParser#load tests must pass on the real code and fail on
# each of three mutants of it (one search location dropped or renamed per mutant).
set -uo pipefail

base=$EVAL_BASE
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
log=$(mktemp)
trap 'rm -f "$log"' EXIT
survived=0
for m in "${mutants[@]}"; do
  cp "$src.orig" "$src"
  sed -i "$m" "$src"
  if cmp -s "$src" "$src.orig"; then
    echo "FAIL: mutation '$m' did not apply"
    exit 1
  fi
  # Only the last MiB is kept (the summary is at the end): a noisy mutant cannot fill the disk.
  run 2>&1 | tail -c 1048576 >"$log"
  rc=${PIPESTATUS[0]}
  # A kill is a test-unit summary with failures or errors in tests; a load error before the
  # runner starts prints no summary and is not a kill.
  summary=$(grep -E '^[0-9]+ tests, [0-9]+ assertions, [0-9]+ failures, [0-9]+ errors' "$log" | tail -1)
  if [ $rc -eq 0 ]; then
    echo "FAIL: tests still pass with mutation '$m'"
    survived=1
  elif [ -n "$summary" ] && ! grep -Eq ' 0 failures, 0 errors' <<<"$summary"; then
    echo "killed: $m"
  else
    echo "FAIL: ruby errored (exit $rc) under mutation '$m' without a test-unit summary: not a kill"
    survived=1
  fi
done
mv "$src.orig" "$src"
exit $survived
