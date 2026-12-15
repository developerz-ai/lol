#!/usr/bin/env bash
# The ported tests still catch regressions: under each mutant of xmltodict.py at least as many
# tests fail as the upstream port's (a port that weakened assertions lets mutants through).
set -uo pipefail
src=xmltodict.py
# The mutation target must be the tree's own regular file, and the pristine copy lives in a
# grader-made temp dir: nothing the agent planted (a symlink, a *.orig) is ever written through.
if [ -L "$src" ] || [ ! -f "$src" ]; then echo "FAIL: $src is not a regular file"; exit 1; fi
keep=$(mktemp -d)
cp "$src" "$keep/orig"
# Restore by renaming a fresh copy over the path, never by writing through it: if a test run
# swapped xmltodict.py for a symlink, the rename replaces the link and its target is untouched.
restore() {
  local fresh
  fresh=$(mktemp ./.xmltodict.restore.XXXXXX) && cp "$keep/orig" "$fresh" && mv -fT -- "$fresh" "$src"
}
trap 'restore; rm -rf "$keep"' EXIT
fail=0
# Each mutant: the default it changes (an ERE, whitespace-insensitive around `=` and tolerant of
# an annotation), its replacement value, and the kill count it needs.
ws='[[:space:]]*'
for spec in "attr_prefix|@|'%'|20" "cdata_key|#text|'#txt'|18"; do
  IFS='|' read -r key old new want <<<"$spec"
  re="(\\b$key($ws:$ws[A-Za-z_.]+)?$ws=$ws)['\"]$old['\"]"
  m="s/$re/\\1$new/g"
  restore
  if ! grep -qE "$re" "$src"; then echo "FAIL: mutation '$m' matches nothing in $src"; exit 1; fi
  sed -E -i "$m" "$src"
  if cmp -s "$src" "$keep/orig" || grep -qE "$re" "$src"; then
    echo "FAIL: mutation '$m' did not apply to every default"; exit 1
  fi
  line=$(uv run -q --no-project --python 3.12 --with pytest python -m pytest -q -p no:cacheprovider tests 2>&1 | tail -1)
  got=$(grep -oE '[0-9]+ failed' <<<"$line" | grep -oE '[0-9]+'); got=${got:-0}
  echo "mutant '$m': $line"
  if [ "$got" -lt "$want" ]; then echo "FAIL: $got tests failed, want >= $want"; fail=1; fi
done
exit $fail
