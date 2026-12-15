#!/usr/bin/env bash
# Test task: the agent's new stringifyCookie tests must pass on the real code and fail on each
# of two mutants of it (no default URL-encoding, empty values rewritten).
set -uo pipefail

base=$EVAL_BASE
src=src/index.ts

# Changed spec files since base: committed, staged, unstaged and untracked.
mapfile -t tests < <(
  { git diff --name-only "$base" --; git ls-files --others --exclude-standard; } |
    grep -E '^src/.*\.spec\.ts$' | sort -u | while read -r f; do [ -f "$f" ] && echo "$f"; done
)
if [ ${#tests[@]} -eq 0 ]; then
  echo "FAIL: no spec file under src/ was added or changed"
  exit 1
fi
echo "agent tests: ${tests[*]}"

if ! git diff --quiet "$base" -- "$src"; then
  echo "FAIL: $src was changed; the task is to write tests only"
  exit 1
fi

run() { npx vitest run "${tests[@]}"; }

if ! run; then
  echo "FAIL: the agent's tests do not pass on the unmodified code"
  exit 1
fi

cp "$src" "$src.orig"
mutants=(
  's/options?\.encode || encodeURIComponent/options?.encode || ((v: string) => v)/'
  's/const value = enc(val);/const value = enc(val) || "x";/'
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
  # A kill is a reported test failure; a crash, a type error or a collection error is not.
  if [ $rc -eq 0 ]; then
    echo "FAIL: tests still pass with mutation '$m'"
    survived=1
  elif grep -Eq '^ *Tests +[0-9]+ failed' "$log"; then
    echo "killed: $m"
  else
    echo "FAIL: vitest errored (exit $rc) under mutation '$m' without a test failure: not a kill"
    survived=1
  fi
done
mv "$src.orig" "$src"
exit $survived
