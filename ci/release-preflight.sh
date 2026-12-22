#!/bin/sh
# The release skill's preconditions, graded before anything is built: release.yml's first job.
#   sh ci/release-preflight.sh vX.Y.Z      (in a full clone, origin/main fetched; GITHUB_REPOSITORY, GH_TOKEN)
# The tag is a version lol releases, annotated, on main, its commit green in ci.yml there, its
# release build on main not red and not still running (the tag's build takes that one's objects:
# 2 minutes, not 8), and not published yet (a published version is never tagged again).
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
# The newest ci.yml run of that commit on main (a push, the nightly or one by hand).
ci=$(gh run list -R "$repo" --workflow ci.yml --branch main --commit "$sha" --limit 1 \
    --json status,conclusion --jq '.[0] // empty | if .status == "completed" then .conclusion else .status end')
[ "$ci" = success ] || fail "ci.yml on $sha is '${ci:-not run}', not success: tag a green commit"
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
echo "release-preflight: $tag ok ($sha, ci.yml green on main)"
