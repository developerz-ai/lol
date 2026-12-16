#!/bin/sh
# The gate: exits 0 only when calc.sh adds.
set -eu
cd "$(dirname "$0")"
got=$(./calc.sh 2 3)
if [ "$got" != 5 ]; then
    echo "FAIL: calc.sh 2 3 = $got, want 5"
    exit 1
fi
echo "ok: calc.sh 2 3 = 5"
