#!/usr/bin/env bash
# Measures lol against the budgets in docs/idea/12-architecture.md and compares the results with
# bench/baseline.json. Fails on a missed budget, a missing baseline, or a regression > 20 %; the
# regression check runs for a metric over its budget too. A metric over budget that
# docs/idea/00-thesis.md § Limits names (`metric` and a number on one line) is a known limit.
# It grades what ships: the static musl binary of ci/build-musl.sh (build/dist-linux/lol) when
# there is one, else the release preset's glibc build, whose size is reported, not graded.
# Timings are only meaningful on a quiet box: wrap in heavy (heavy bench/run.sh).
#
#   bench/run.sh [--fast] [--record] [--budgets-only] [--lol <path>]
#     --fast    fewer samples (bin/check)
#     --record  write the results to bench/baseline.json instead of comparing; commit it in a PR
#               that explains the delta
#     --budgets-only  grade the budgets, not the change against the baseline: a release runner is
#               another machine than the one the baseline was recorded on, so its timings are not
#               comparable with it; the budgets hold on any box
#     --lol     measure this binary instead of the musl artifact or the release preset (and skip
#               the kernel budgets, which grade this tree's code)
set -euo pipefail
cd "$(dirname "$0")/.."
source bench/lib.sh

fast=0 record=0 budgets_only=0 lol=""
while (($#)); do
  case $1 in
    --fast) fast=1 ;;
    --record) record=1 ;;
    --budgets-only) budgets_only=1 ;;
    --lol) lol=${2:?--lol needs a path}; shift ;;
    *) echo "usage: bench/run.sh [--fast] [--record] [--budgets-only] [--lol <path>]" >&2; exit 2 ;;
  esac
  shift
done

build_harness
if [[ -z $lol ]]; then
  # The kernels are this tree's code, not the --lol binary's: graded only when building the tree.
  kernels=$(build_release_target lol_bench_kernels)
  "$kernels" --check bench/kernels.json
  if [[ -x build/dist-linux/lol ]]; then
    lol=build/dist-linux/lol # ci/build-musl.sh's output: what ships
  else
    lol=$(build_release_lol)
  fi
fi
[[ -x $lol ]] || { echo "bench: $lol is not an executable" >&2; exit 2; }
compare_args=(--limits docs/idea/00-thesis.md)
((budgets_only)) && compare_args+=(--tolerance inf) # no regression is "> inf"
if is_static "$lol"; then
  echo "bench: grading $lol (static, as shipped)"
else
  echo "bench: $lol is a glibc build: its size is reported, not graded (ci/build-musl.sh builds the shipped one)"
  compare_args+=(--ungraded "binary_mb:glibc")
fi

# Size is the shipped size: the release workflow strips, so measure a stripped copy.
cp "$lol" "$bench_out/lol.stripped"
strip --strip-all "$bench_out/lol.stripped"

runs=30
((fast)) && runs=10
"$bench_harness" run --lol "$lol" --binary "$bench_out/lol.stripped" --runs "$runs" \
  --out "$bench_out/results.json"

if ((record)); then
  is_static "$lol" || echo "bench: recording a glibc build: binary_mb is not what ships" >&2
  cp "$bench_out/results.json" bench/baseline.json
  echo "bench: recorded bench/baseline.json"
  exit 0
fi
"$bench_harness" compare --results "$bench_out/results.json" --baseline bench/baseline.json \
  --budgets bench/budgets.json "${compare_args[@]}"
