#!/usr/bin/env bash
# Docs task: README.rst "Custom Type Conversions" must document extra_types (keyword, which
# functions take it, key/value meaning) with an underscore-delimited with_pattern example,
# and every README doctest must still pass.
set -uo pipefail

section=$(awk '/^Custom Type Conversions/{on=1} /^Potential Gotchas/{on=0} on' README.rst)
if [ -z "$section" ]; then
  echo "FAIL: README.rst has no 'Custom Type Conversions' section"
  exit 1
fi

fail=0
need() {  # need <description> <extended regex>
  if grep -Eq -- "$2" <<<"$section"; then echo "ok: $1"; else echo "FAIL: missing $1"; fail=1; fi
}
need "the extra_types name" 'extra_types'
need "a call passing extra_types= as a keyword" 'extra_types *= *\{'
need "search() takes it" 'search\(\)|``search``'
need "findall() takes it" 'findall\(\)|``findall``'
need "compile() takes it" 'compile\(\)|``compile``'
need "Parser takes it" 'Parser\b'
need "keys are the type names used in format fields" '[Kk]ey|type name'
need "an underscore-delimited fields example" '\}_\{'

if ! PYTHONPATH=. uv run -q --no-project --python 3.12 --with pytest \
    python -m pytest -q -p no:cacheprovider -o addopts='' --doctest-glob=README.rst README.rst; then
  echo "FAIL: README.rst doctests fail"
  fail=1
fi
exit $fail
