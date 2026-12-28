#!/bin/sh
# Release notes as markdown: ci/release-notes.sh <tag>
# What changed for a user is docs/changelog/<version>.md of the tagged commit, which the site shows
# too; under it how to install, and the link to every commit since the release before. A candidate
# has the file of the version it is for.
set -eu
tag=${1:?usage: ci/release-notes.sh <tag>}
fail() {
    echo "release-notes: $*" >&2
    exit 1
}
case $tag in # it goes into a command readers paste into a shell
*[!0-9A-Za-z.-]*) fail "refusing tag '$tag'" ;;
esac
git rev-parse -q --verify "$tag^{commit}" >/dev/null || fail "no tag $tag"

version=${tag#v}
file=docs/changelog/${version%%-*}.md
# Without its title and date, which a release has of its own. A link is written for the file's
# directory; a release has none.
blob=https://github.com/developerz-ai/lol/blob/$tag/docs
notes=$(git show "$tag:$file" 2>/dev/null |
    awk 'told; /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]$/ { told = 1 }' |
    sed -E -e "s#\]\(\.\./#]($blob/#g" -e "s#\]\(([0-9a-z.]+\.md)#]($blob/changelog/\1#g")
[ -n "$notes" ] ||
    fail "$tag has no $file: write what changes for a user (title, date, text), its line in CHANGELOG.md, and tag that commit"

# A pre-release compares with the tag before it, a release with the release before it.
# install.sh installs the latest release, never a pre-release, unless LOL_VERSION names one.
case $tag in
*-*)
    prev=$(git describe --tags --abbrev=0 "$tag^" 2>/dev/null || true)
    install="curl -fsSL https://developerz-ai.github.io/lol/install.sh | LOL_VERSION=$tag sh   # or: lol update --pre"
    ;;
*)
    prev=$(git describe --tags --abbrev=0 --exclude '*-*' "$tag^" 2>/dev/null || true)
    install='curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh   # or: lol update'
    ;;
esac

cat <<NOTES
$(printf '%s\n' "$notes" | sed '/./,$!d')

## Install

\`\`\`sh
$install
\`\`\`

Linux (x86_64 and aarch64, static) and macOS 15 or newer on Apple silicon. \`SHA256SUMS\` is signed
with the lol release key (Ed25519: \`SHA256SUMS.sig\` for OpenSSL, \`SHA256SUMS.sshsig\` for
ssh-keygen); \`install.sh\` and \`lol update\` verify it. Build provenance:
\`gh attestation verify lol-linux-x86_64.gz --repo developerz-ai/lol\`.
${prev:+
**Every commit**: https://github.com/developerz-ai/lol/compare/$prev...$tag}
NOTES
