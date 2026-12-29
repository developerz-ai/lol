#!/usr/bin/env bash
# Measures lol against the budgets in docs/idea/12-architecture.md and compares the results with
# bench/baseline.json. Fails on a missed budget, a missing baseline, or a regression > 20 % (a timing
# only against a baseline of the same machine); that check runs for a metric over its budget too. A
# metric over budget that docs/idea/00-thesis.md § Limits names (`metric` and a number on one line)
# is a known limit.
# It grades what ships: the static musl binary of ci/build-musl.sh (build/dist-linux/lol) when
# there is one, else the release preset's glibc build, whose size is reported, not graded.
# Timings are only meaningful on a quiet box: wrap in heavy (heavy bench/run.sh).
#
#   bench/run.sh [--fast] [--record] [--budgets-only] [--memory] [--lol <path>]
#     --fast    fewer samples
#     --record  write the results to bench/baseline.json instead of comparing; commit it in a PR
#               that explains the delta
#     --budgets-only  grade the budgets, not the change against the baseline: a release runner is
#               another machine than the one the baseline was recorded on, so its timings are not
#               comparable with it; the budgets hold on any box
#     --memory  grade the memory budgets only (binary_mb, idle_rss_mb, stream_rss_mb) and report
#               the timings: release.yml's budgets job, on a shared runner's pull request build
#     --lol     measure this binary instead of the musl artifact or the release preset (and skip
#               the kernel budgets, which grade this tree's code)
#
# Exit codes: 0 green · 1 a budget or the baseline is missed · 64 bad usage · 75 vcpkg is missing
# (building lol needs it: run bin/setup, or pass --lol)
set -euo pipefail
cd "$(dirname "$0")/.."
source bench/lib.sh

usage() { echo "usage: bench/run.sh [--fast] [--record] [--budgets-only] [--memory] [--lol <path>]" >&2; exit 64; }
fast=0 record=0 budgets_only=0 memory=0 lol=""
while (($#)); do
  case $1 in
    -h | --help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
    --fast) fast=1 ;;
    --record) record=1 ;;
    --budgets-only) budgets_only=1 ;;
    --memory) memory=1 ;;
    --lol) (($# > 1)) || usage; lol=$2; shift ;;
    *) usage ;;
  esac
  shift
done
# Building lol needs vcpkg; a --lol binary does not.
if [[ -z $lol ]]; then
  source bin/lib.sh
  lol_script=bench/run.sh
  need_vcpkg
fi

build_harness
if [[ -z $lol ]]; then
  # The kernels are this tree's code, not the --lol binary's: graded only when building the tree.
  kernels=$(build_release_target lol_bench_kernels)
  "$kernels" --check bench/kernels.json
  musl=build/dist-linux/lol # ci/build-musl.sh's output: what ships
  if [[ -x $musl && -z $(find src cmake CMakeLists.txt vcpkg.json -newer "$musl" -print -quit) ]]; then
    lol=$musl
  else
    [[ -x $musl ]] && echo "bench: $musl is older than the source: not graded (run ci/build-musl.sh, or pass --lol)" >&2
    lol=$(build_release_lol)
  fi
fi
[[ -x $lol ]] || { echo "bench: $lol is not an executable" >&2; exit 64; }
compare_args=(--limits docs/idea/00-thesis.md)
ungraded=()
((memory)) && ungraded+=("$(memory_ungraded bench/budgets.json)")
if is_static "$lol"; then
  echo "bench: grading $lol (static, as shipped)"
else
  echo "bench: $lol is a glibc build: its size is reported, not graded (ci/build-musl.sh builds the shipped one)"
  ungraded+=("binary_mb:glibc")
fi
if ((${#ungraded[@]})); then
  joined=$(IFS=,; echo "${ungraded[*]}")
  compare_args+=(--ungraded "$joined")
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
# Budgets only (a release runner is not the baseline's box): the results are their own baseline,
# so nothing regresses and a metric the baseline lacks still grades against its budget.
baseline=bench/baseline.json
((budgets_only)) && baseline=$bench_out/results.json
"$bench_harness" compare --results "$bench_out/results.json" --baseline "$baseline" \
  --budgets bench/budgets.json "${compare_args[@]}"
