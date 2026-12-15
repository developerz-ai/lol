#!/usr/bin/env bash
# Measures lol against the budgets in docs/idea/12-architecture.md and compares the results with
# bench/baseline.json. Fails on a missed budget, a missing baseline, or a regression > 20 %.
# Timings are only meaningful on a quiet box: wrap in heavy (heavy bench/run.sh).
#
#   bench/run.sh [--fast] [--record] [--lol <path>]
#     --fast    fewer samples (bin/check)
#     --record  write the results to bench/baseline.json instead of comparing; commit it in a PR
#               that explains the delta
#     --lol     measure this binary instead of building the release preset (and skip the kernel
#               budgets, which grade this tree's code)
set -euo pipefail
cd "$(dirname "$0")/.."
source bench/lib.sh

fast=0 record=0 lol=""
while (($#)); do
  case $1 in
    --fast) fast=1 ;;
    --record) record=1 ;;
    --lol) lol=${2:?--lol needs a path}; shift ;;
    *) echo "usage: bench/run.sh [--fast] [--record] [--lol <path>]" >&2; exit 2 ;;
  esac
  shift
done

build_harness
if [[ -z $lol ]]; then
  # The kernels are this tree's code, not the --lol binary's: graded only when building the tree.
  kernels=$(build_release_target lol_bench_kernels)
  "$kernels" --check bench/kernels.json
  lol=$(build_release_lol)
fi
[[ -x $lol ]] || { echo "bench: $lol is not an executable" >&2; exit 2; }

# Size is the shipped size: the release workflow strips, so measure a stripped copy.
cp "$lol" "$bench_out/lol.stripped"
strip --strip-all "$bench_out/lol.stripped"

runs=30
((fast)) && runs=10
"$bench_harness" run --lol "$lol" --binary "$bench_out/lol.stripped" --runs "$runs" \
  --out "$bench_out/results.json"

if ((record)); then
  cp "$bench_out/results.json" bench/baseline.json
  echo "bench: recorded bench/baseline.json"
  exit 0
fi
"$bench_harness" compare --results "$bench_out/results.json" --baseline bench/baseline.json \
  --budgets bench/budgets.json
