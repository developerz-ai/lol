#!/usr/bin/env bash
# bin/doctor on a throwaway repo: which .claude/worktrees are stale, and what --prune removes.
# shellcheck source=tests/scripts/support.sh
source "$(dirname "$0")/support.sh"
export PATH=$src/tests/scripts/fakes:$PATH FAKE_GH=$scratch/gh VCPKG_ROOT=$scratch/no-vcpkg
mkdir -p "$FAKE_GH"
repo=$scratch/repo
fixture_repo "$repo" doctor
cd "$repo"

# tree <name> [pushed]: a .claude/worktrees checkout on a new branch from origin/main, pushed if
# asked.
tree() {
    local dir=.claude/worktrees/$1
    git worktree add -q -b "$1" "$dir" origin/main
    echo "$1" > "$dir/$1.txt"
    git -C "$dir" add -A
    git -C "$dir" commit -qm "$1"
    if [[ -n ${2:-} ]]; then git -C "$dir" push -q -u origin "$1"; fi
}
tree fresh         # never pushed: in flight
tree pushed yes    # pushed, still on origin: in flight
tree gone yes      # pushed, then deleted on origin (a merged PR's branch)
git push -q origin --delete gone
tree landed yes    # pushed and merged into main
git merge -q --no-edit landed
git push -q origin main
tree dirty yes     # gone from origin, but holds uncommitted work
git push -q origin --delete dirty
echo wip > .claude/worktrees/dirty/wip.txt
mkdir -p build/oops

# ---- the findings first ----------------------------------------------------------------------
out=$(bin/doctor 2>&1) && status=0 || status=$?
expect_eq "findings exit 1" 1 "$status"
expect_has "gone branch" ".claude/worktrees/gone" "$(grep FIX <<< "$out")"
expect_has "landed branch" "landed is merged into origin/main" "$out"
expect_has "dirty is stale too" ".claude/worktrees/dirty" "$(grep FIX <<< "$out")"
expect_has "fresh is in flight" ".claude/worktrees/fresh (" "$(grep '  ok ' <<< "$out")"
expect_has "pushed is in flight" ".claude/worktrees/pushed (" "$(grep '  ok ' <<< "$out")"
expect_has "stray build dir" "build/oops" "$out"
expect_has "missing vcpkg" "no vcpkg at" "$out"

out=$(bin/doctor --prune 2>&1) || true
expect_has "dirty kept" "has uncommitted changes: kept" "$out"
[[ ! -d .claude/worktrees/gone && ! -d .claude/worktrees/landed ]] || fail "prune left a stale worktree"
[[ -d .claude/worktrees/fresh && -d .claude/worktrees/pushed && -d .claude/worktrees/dirty ]] || fail "prune removed a live worktree"
expect_eq "a landed branch is deleted" "" "$(git branch --list landed)"
expect_eq "a gone branch with commits nowhere else is kept" "  gone" "$(git branch --list gone)"
expect_has "says why it kept it" "kept branch gone" "$out"

# Offline: a failed remote listing never makes a live branch look gone.
git remote set-url origin "$scratch/nowhere.git"
out=$(bin/doctor 2>&1) || true
expect_has "offline is said" "ls-remote origin failed" "$out"
expect_has "pushed stays in flight offline" ".claude/worktrees/pushed (" "$(grep '  ok ' <<< "$out")"

out=$(bin/doctor -h 2>&1)
expect_has "help" "Usage: bin/doctor" "$out"

done_testing
