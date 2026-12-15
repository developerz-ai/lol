#!/usr/bin/env bash
# bin/integrate on a throwaway repo: a conflict, a merge that breaks the build, a clean merge, and
# that it leaves no worktree, branch or process behind.
# shellcheck source=tests/scripts/support.sh
source "$(dirname "$0")/support.sh"
repo=$scratch/repo
fixture_repo "$repo" integrate
cd "$repo"
echo base > a.txt
git add a.txt
git commit -qm a
git push -q origin main

# branch <name> <file> <content>: a branch on origin from main that writes <content> to <file>.
branch() {
    git switch -q -c "$1" main
    echo "$3" > "$2"
    git add "$2"
    git commit -qm "$1"
    git push -q origin "$1"
    git switch -q main
}
branch ok b.txt fine
branch c1 a.txt one
branch c2 a.txt two
branch broken c.txt BROKEN

# The build fails, like a compiler, when a merged file holds BROKEN; the tests always pass.
export LOL_INTEGRATE_BUILD='if grep -l BROKEN ./*.txt; then echo "c.txt:1:1: error: planted"; exit 1; fi'
export LOL_INTEGRATE_TEST='echo "100% tests passed, 0 tests failed out of 3"'

# ---- the failure cases first ---------------------------------------------------------------------
out=$(bin/integrate ok c1 c2 broken missing 2>&1) && status=0 || status=$?
expect_eq "red run exit" 1 "$status"
expect_has "clean merge" "ok: merged and built" "$out"
expect_has "first of two edits merges" "c1: merged and built" "$out"
expect_has "conflict names the file" "c2: CONFLICT in a.txt" "$out"
expect_has "compile error blamed" "broken: COMPILE ERROR once merged" "$out"
expect_has "compile error excerpt" "c.txt:1:1: error: planted" "$out"
expect_has "unknown branch" "missing: not found on origin" "$out"
expect_has "tests ran on what merged" "tests pass on all 2 merged target(s)" "$out"
expect_eq "no worktree left" "1" "$(git worktree list | wc -l | tr -d ' ')"
expect_eq "no branch left" "" "$(git branch --list 'integrate-*')"
expect_has "logs kept" "planted" "$(cat tmp/lol/integrate/broken.log)"

export LOL_INTEGRATE_TEST='echo "The following tests FAILED:"; printf "\t  4 - store: x (Failed)\n"; exit 8'
out=$(bin/integrate ok 2>&1) && status=0 || status=$?
expect_eq "failing tests are red" 1 "$status"
expect_has "failed test named" "4 - store: x (Failed)" "$out"

# ---- passing --------------------------------------------------------------------------------------
export LOL_INTEGRATE_TEST='echo "100% tests passed, 0 tests failed out of 3"'
out=$(bin/integrate ok c1 2>&1) && status=0 || status=$?
expect_eq "green run exit" 0 "$status"
expect_has "green verdict" "bin/integrate: green" "$out"
expect_eq "no worktree left after green" "1" "$(git worktree list | wc -l | tr -d ' ')"

done_testing
