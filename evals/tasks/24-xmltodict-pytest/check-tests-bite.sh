#!/usr/bin/env bash
# The ported tests still catch regressions: under each mutant of xmltodict.py at least as many
# tests fail as the upstream port's (a port that weakened assertions lets mutants through).
set -uo pipefail
src=xmltodict.py
cp "$src" "$src.orig"
trap 'mv "$src.orig" "$src"' EXIT
fail=0
for spec in "s/attr_prefix=['\"]@['\"]/attr_prefix='%'/g:20" "s/cdata_key=['\"]#text['\"]/cdata_key='#txt'/g:18"; do
  m=${spec%:*}; want=${spec##*:}
  cp "$src.orig" "$src"
  sed -i "$m" "$src"
  if cmp -s "$src" "$src.orig"; then echo "FAIL: mutation '$m' did not apply"; exit 1; fi
  line=$(uv run -q --no-project --python 3.12 --with pytest python -m pytest -q -p no:cacheprovider tests 2>&1 | tail -1)
  got=$(grep -oE '[0-9]+ failed' <<<"$line" | grep -oE '[0-9]+'); got=${got:-0}
  echo "mutant '$m': $line"
  if [ "$got" -lt "$want" ]; then echo "FAIL: $got tests failed, want >= $want"; fail=1; fi
done
exit $fail
