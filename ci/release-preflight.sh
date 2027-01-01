#!/bin/sh
# The release skill's preconditions, graded before anything is built: release.yml's first job.
#   sh ci/release-preflight.sh vX.Y.Z      (in a full clone, origin/main fetched; GITHUB_REPOSITORY, GH_TOKEN)
# The tag is a version lol releases, annotated, on main, with what it changes for a user in
# docs/changelog/ (the release notes; a break opens them), its commit green in ci.yml there, a run of
# every job (the nightly's: the long tests, macOS's end-to-end ones, GCC's newest) green on the same
# files, its release build on main not red and not still running (the tag's build takes that one's
# objects: 2 minutes, not 8), not published yet (a published version is never tagged again), and above
# every published one: `lol update --pre` takes the highest there is, in the `verify` job as at home,
# so a lower one would be out before `verify` turned red.
# Exit codes: 0 the tag may be released · 1 it may not (the reason is printed) · 64 usage
set -eu
tag=${1:?usage: release-preflight.sh <tag>}
repo=${GITHUB_REPOSITORY:?}
fail() {
    echo "release-preflight: $tag: $*" >&2
    exit 1
}

sh "$(dirname "$0")/check-version.sh" "${tag#v}" 2>/dev/null ||
    fail "not a version like v0.1.0 or v0.2.0-rc.1 (ci/check-version.sh)"
[ "$(git cat-file -t "refs/tags/$tag" 2>/dev/null)" = tag ] ||
    fail "not an annotated tag: git tag -a $tag -m \"lol $tag\" <sha>"
sha=$(git rev-parse "refs/tags/$tag^{commit}")
git merge-base --is-ancestor "$sha" origin/main ||
    fail "$sha is not on main: tag a commit of main"
notes=$(sh "$(dirname "$0")/release-notes.sh" "$tag" 2>&1) || fail "$notes"
last=$(git describe --tags --abbrev=0 --exclude '*-*' "$tag^" 2>/dev/null || true)
# A subject with a `!`, or the footer. A body may quote such a subject: `git log --grep` reads both.
breaks=$({
    git log --format='%h %s' "${last:+$last..}$tag" | grep -E '^[0-9a-f]+ [a-z]+(\([^)]*\))?!: ' || true
    git log -E --grep='^BREAKING[ -]CHANGE: ' --format='%h %s' "${last:+$last..}$tag"
} | sort -u)
if [ -n "$breaks" ]; then
    case $notes in
    '**Breaking:**'*) ;;
    *) fail "its file in docs/changelog/ does not open with \"**Breaking:** …\", and these commits break something: $breaks" ;;
    esac
fi
# The newest ci.yml run of that commit on main (a push, the nightly or one by hand).
ci=$(gh run list -R "$repo" --workflow ci.yml --branch main --commit "$sha" --limit 1 \
    --json status,conclusion --jq '.[0] // empty | if .status == "completed" then .conclusion else .status end')
[ "$ci" = success ] || fail "ci.yml on $sha is '${ci:-not run}', not success: tag a green commit"
# What only the nightly and a run by hand do. Files count, not the commit: one on the PR's branch, on top
# of main, has graded the merge too. The newest that ended decides; one that failed for the runner's
# sake passes by `gh run rerun <id> --failed`.
tree=$(git rev-parse "$sha^{tree}")
whole=
for event in workflow_dispatch schedule; do
    found=$(gh api "repos/$repo/actions/workflows/ci.yml/runs?event=$event&per_page=50" --jq '
        .workflow_runs[] | select(.head_commit.tree_id == "'"$tree"'") |
        "\(.id) \(.status) \(.conclusion // "")"') ||
        fail "cannot list ci.yml's runs: gh api 'repos/$repo/actions/workflows/ci.yml/runs?event=$event'"
    whole=$(printf '%s\n%s\n' "$whole" "$found" | grep . | sort -rn || true)
done
ended=$(printf '%s\n' "$whole" | grep ' completed ' | head -n 1 || true)
case "$ended" in
*' success') ;;
?*) fail "the run of every job is red: gh run view ${ended%% *} --log-failed" ;;
*)
    [ -z "$whole" ] ||
        fail "the run of every job goes on: gh run watch ${whole%% *} --exit-status, then this again"
    fail "no run of every job on these files: gh workflow run ci.yml --ref main (40 minutes), then this again"
    ;;
esac
# A commit that touched nothing in the binary has no release.yml run: main's last one serves.
musl=$(gh run list -R "$repo" --workflow release.yml --branch main --commit "$sha" --limit 1 \
    --json databaseId,status,conclusion --jq '.[0] // empty | "\(.databaseId) \(.status) \(.conclusion)"')
case $musl in
'' | *" completed success" | *" completed cancelled") ;;
*" completed "*) fail "main's release build of $sha is red: gh run view ${musl%% *} --log-failed" ;;
*) fail "main still builds $sha: gh run watch ${musl%% *} --exit-status, then this again (after a push of the tag: gh run rerun --failed)" ;;
esac
if out=$(gh api "repos/$repo/releases/tags/$tag" 2>&1); then
    fail "already published: never re-tag a version, tag the next one"
fi
case $out in
*"HTTP 404"*) ;;
*) fail "cannot tell whether it is published: $out" ;;
esac
# SemVer's order is jq's own: numbers below words, a shorter list below a longer, a release above its rcs.
newer=$(gh api "repos/$repo/releases?per_page=100" --jq '
    def key: ltrimstr("v") | split("-") | (.[0] | split(".") | map(tonumber)) +
        if length > 1 then [0, (.[1:] | join("-") | split(".") | map(tonumber? // .))] else [1] end;
    map(select(.draft | not) | .tag_name | select(key > ("'"$tag"'" | key))) | max_by(key) // empty') ||
    fail "cannot list the releases: gh api repos/$repo/releases"
[ -z "$newer" ] || fail "$newer is published and newer: tag a version above it"
echo "release-preflight: $tag ok ($sha, ci.yml green on main)"
