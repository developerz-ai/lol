#!/bin/sh
# Moves the branch vN to the release vN.Y.Z: what `uses: developerz-ai/lol@vN` gets.
#   sh ci/release-major.sh vX.Y.Z [<commit>]   (in a full clone with push rights; release.yml's last job)
# <commit> is the one the release was built from and verified at: a tag that points elsewhere by now
# moves nothing.
# A branch, not a tag: a tag that moves makes `git fetch --tags` fail in every clone that has it
# (docs/decisions/023-github-action.md). Never forced, so git itself refuses to move it back.
set -eu
tag=${1:?usage: release-major.sh <tag> [<commit>]}
sh "$(dirname "$0")/check-version.sh" "${tag#v}"
case $tag in
*-*)
    echo "release-major: $tag is a candidate: ${tag%%.*} stays where it is"
    exit 0
    ;;
esac
commit=$(git rev-parse --verify "refs/tags/$tag^{commit}")
[ "$commit" = "${2:-$commit}" ] || {
    echo "release-major: $tag points elsewhere ($commit) than the release that was verified ($2)" >&2
    exit 1
}
git push origin "$commit:refs/heads/${tag%%.*}"
