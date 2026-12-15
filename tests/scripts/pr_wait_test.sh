#!/usr/bin/env bash
# bin/pr-wait against a fake gh: the exit codes (0 ready, 1 red, 2 timeout, 64 usage), the summary,
# the failed-log excerpt and the developerz.ai head check.
# shellcheck source=tests/scripts/support.sh
source "$(dirname "$0")/support.sh"
export PATH=$src/tests/scripts/fakes:$PATH FAKE_GH=$scratch/gh LOL_REQUIRED_CHECKS=ci
head=1111111111111111111111111111111111111111
old=2222222222222222222222222222222222222222

# scenario <checks> [review head] [critical major]: reset the fake's state.
scenario() {
    rm -rf "$FAKE_GH"
    mkdir -p "$FAKE_GH"
    printf 'https://github.com/o/r/pull/7\t%s\tfeat/x\tOPEN\n' "$head" > "$FAKE_GH/view.tsv"
    printf '%b' "$1" > "$FAKE_GH/checks.tsv"
    if [[ -n ${2:-} ]]; then
        printf '<!-- dz-reviewed-head: %s -->\n\n**Verdict: Commented.**\n\nCritical %s · Major %s · Minor 1 · Nit 0\n' \
            "$2" "${3:-0}" "${4:-0}" > "$FAKE_GH/review.md"
    fi
}
green='ci\tpass\thttps://github.com/o/r/actions/runs/5/job/6\ndeveloperz.ai review\tpass\thttps://www.example.com\n'
run() { out=$("$src/bin/pr-wait" "$@" 2>&1) && status=0 || status=$?; }

# ---- failure cases first ---------------------------------------------------------------------
scenario 'ci\tfail\thttps://github.com/o/r/actions/runs/5/job/6\nother\tpending\t\n'
printf 'build\tstep\t2026-12-15T02:00:00.0000000Z src/a.cpp:1:2: error: boom\nbuild\tstep\t2026-12-15T02:00:01.0000000Z src/a.cpp:1:2: error: boom\nbuild\tstep\t2026-12-15T02:00:02.0000000Z unrelated chatter\n' > "$FAKE_GH/log.txt"
run 7 --timeout 5s
expect_eq "a failed check is red at once" 1 "$status"
expect_has "red summary" "#7 feat/x at 111111111: red" "$out"
expect_has "failed log excerpt" "src/a.cpp:1:2: error: boom" "$out"
expect_eq "excerpt deduped" 1 "$(grep -c 'error: boom' <<< "$out")"
expect_lacks "excerpt filtered" "unrelated chatter" "$out"
expect_has "the job is fetched by id" "run view 5 --job 6 --log-failed" "$(cat "$FAKE_GH/calls")"

scenario "$green" "$head" 0 2
run 7
expect_eq "major findings on the head are red" 1 "$status"
expect_has "finding counts shown" "Critical 0 · Major 2" "$out"

scenario "$green" "$old" 0 0
SECONDS=0
run 7 --timeout 2s
expect_eq "a review of an older head times out" 2 "$status"
expect_has "older head named" "an older head 222222222" "$out"
expect_has "timeout said" "timed out after 2s" "$out"

scenario "$green" "$head" 0 0
touch "$FAKE_GH/review.fail"
run 7 --timeout 1s
expect_eq "an unreadable review list is not a clean review" 2 "$status"
expect_has "says the reviews could not be read" "could not be read" "$out"

scenario "$green" "$head"
printf '<!-- dz-reviewed-head: %s -->\n**Verdict: Changes requested.**\n' "$head" > "$FAKE_GH/review.md"
run 7
expect_eq "a review of the head without counts is red" 1 "$status"

scenario 'other\tpass\t\n'
run 7 --timeout 1s
expect_eq "a required check not registered yet is pending" 2 "$status"
expect_has "names the missing required check" "missing  ci (required" "$out"

run 7 --timeout 1x
expect_eq "bad timeout is a usage error" 64 "$status"
run --timeout 1m
expect_eq "no PR is a usage error" 64 "$status"

# ---- passing cases ---------------------------------------------------------------------------
scenario "$green" "$head" 0 0
run 7
expect_eq "green with a clean review of the head is ready" 0 "$status"
expect_has "ready summary" "merge-ready" "$out"
expect_has "review on head" "Commented. on current head" "$out"
expect_has "merge pinned to the verified head" "--match-head-commit $head" "$out"

scenario 'ci\tpass\t\n'
run 7
expect_eq "no developerz.ai at all: green checks are enough" 0 "$status"

# Pending, then an event lands the green state: woken by the listener, not a poll.
scenario 'ci\tpending\t\ndeveloperz.ai review\tpending\t\n'
mkdir -p "$FAKE_GH/next"
printf '%b' "$green" > "$FAKE_GH/next/checks.tsv"
printf '<!-- dz-reviewed-head: %s -->\n**Verdict: Commented.**\nCritical 0 · Major 0 · Minor 0 · Nit 0\n' "$head" > "$FAKE_GH/next/review.md"
run 7 --timeout 20s
expect_eq "an event moves pending to ready" 0 "$status"
expect_eq "one listen, no poll" 1 "$(grep -c '^event listen' "$FAKE_GH/calls")"

done_testing
