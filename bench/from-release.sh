#!/usr/bin/env bash
# A release's own bench run (release.yml's `bench` job, on the binary that ships) becomes
# bench/baseline.json and its entry of bench/history.json. Run it once a release is out, and commit
# both files with the README's numbers, version, date and run (site/build.test.ts holds them equal
# to the history's newest entry) in one PR.
#
#   bench/from-release.sh <tag> [--into <dir>]     # e.g. v1.4.0; <dir>: bench
#
# Needs gh (logged in) and jq. Running it again for a tag replaces that tag's entry.
# Exit codes: 0 written · 1 no run, or its results are not whole · 64 bad usage
set -euo pipefail
cd "$(dirname "$0")/.."

usage() { echo "usage: bench/from-release.sh <tag> [--into <dir>]" >&2; exit 64; }
repo=developerz-ai/lol
tag='' into=bench
while (($#)); do
  case $1 in
    -h | --help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
    --into) (($# > 1)) || usage; into=$2; shift ;;
    *) [[ -z $tag && $1 =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-rc\.[0-9]+)?$ ]] || usage; tag=$1 ;;
  esac
  shift
done
[[ -n $tag ]] || usage

run=$(gh run list --repo "$repo" --workflow release.yml --branch "$tag" --event push --limit 1 \
  --json databaseId,createdAt --jq '.[] | "\(.databaseId) \(.createdAt[0:10])"')
[[ -n $run ]] || { echo "bench: no release run of $tag" >&2; exit 1; }
read -r id date <<<"$run"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
gh run download "$id" --repo "$repo" --name bench --dir "$tmp"

# Every budgeted metric and the machine, or nothing is written.
jq --exit-status --slurpfile budgets bench/budgets.json --arg release "$tag" --arg date "$date" \
  --arg source "https://github.com/$repo/actions/runs/$id" '
  . as $results | ($budgets[0] | keys_unsorted) as $keys
  | if (.machine | type) == "string" and all($keys[]; $results[.] | type == "number") then
      {release: $release, date: $date, machine, source: $source,
       metrics: ($keys | map({(.): $results[.]}) | add)}
    else empty end' "$tmp/results.json" >"$tmp/entry.json" ||
  { echo "bench: run $id lacks a metric of bench/budgets.json, or its machine" >&2; exit 1; }
jq --slurpfile entry "$tmp/entry.json" 'map(select(.release != $entry[0].release)) + $entry
  | sort_by(.source | split("/") | last | tonumber)' "$into/history.json" >"$tmp/history.json"
cp "$tmp/history.json" "$into/history.json"
cp "$tmp/results.json" "$into/baseline.json"
echo "bench: $tag is in $into/baseline.json and $into/history.json; for the README's table:"
jq -r '"  \(.release), \(.date), \(.machine)", (.metrics | to_entries[] | "  \(.key) \(.value)")' "$tmp/entry.json"
