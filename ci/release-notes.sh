#!/bin/sh
# Release notes from conventional commits: ci/release-notes.sh <tag>  (prints markdown)
# Groups the commits since the previous tag by type, Breaking first: a `type!:` subject or a
# `BREAKING CHANGE:` footer; then features, fixes, performance, docs and the other conventional
# types. A breaking commit is listed once, under Breaking. Merges and unconventional subjects are
# left out.
set -eu
tag=${1:?usage: ci/release-notes.sh <tag>}
case $tag in # it goes into a command readers paste into a shell
*[!0-9A-Za-z.-]*)
    echo "release-notes: refusing tag '$tag'" >&2
    exit 1
    ;;
esac
git rev-parse -q --verify "$tag^{commit}" >/dev/null || {
    echo "release-notes: no tag $tag" >&2
    exit 1
}
# A pre-release compares with the tag before it; a release with the last release, so its notes
# include what its own release candidates brought.
# A new major (vN.0.0) covers the whole line before it, from that line's first release: its
# notes are what an upgrade from any vN-1 release brings.
case $tag in
*-*) pre=1 prev=$(git describe --tags --abbrev=0 "$tag^" 2>/dev/null || true) ;;
v*.0.0)
    pre=''
    major=${tag#v}
    major=${major%%.*}
    prev=$(git tag -l "v$((major - 1)).*" --sort=v:refname | grep -vE -- '-' | head -n 1 || true)
    [ -n "$prev" ] || prev=$(git describe --tags --abbrev=0 --exclude '*-*' "$tag^" 2>/dev/null || true)
    ;;
*) pre='' prev=$(git describe --tags --abbrev=0 --exclude '*-*' "$tag^" 2>/dev/null || true) ;;
esac
range=${prev:+$prev..}$tag

# One line per commit: B<TAB>subject when it breaks something, else -<TAB>subject.
commits=$(git log --no-merges --format='%s%x1f%b%x1e' "$range" | awk 'BEGIN { RS = "\036"; FS = "\037" }
    { sub(/^\n+/, "", $1); if ($1 == "") next
      broken = $1 ~ /^[a-z]+(\([^)]*\))?!: / || $2 ~ /(^|\n)BREAKING[ -]CHANGE: /
      print (broken ? "B" : "-") "\t" $1 }')

# <title> <B or -> <type regex>: the matching subjects as "* scope: text".
section() {
    lines=$(printf '%s\n' "$commits" | grep -E "^$2	($3)(\([^)]*\))?!?: " | cut -f2- |
        sed -E 's/^[a-z]+(\(([^)]*)\))?!?: /* \2: /; s/^\* : /* /') || true
    [ -z "$lines" ] || printf '## %s\n\n%s\n\n' "$1" "$lines"
}

types='feat|fix|perf|docs|refactor|build|ci|test|chore|style|revert'
section Breaking B "$types"
section Features - feat
section Fixes - fix
section Performance - perf
section Docs - docs
section Other - 'refactor|build|ci|test|chore|style|revert'

# install.sh installs the latest release, never a pre-release, unless LOL_VERSION names one.
if [ -n "$pre" ]; then
    install="curl -fsSL https://developerz-ai.github.io/lol/install.sh | LOL_VERSION=$tag sh   # or: lol update --pre"
else
    install='curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh   # or: lol update'
fi

cat <<NOTES
## Install

\`\`\`sh
$install
\`\`\`

Static Linux binaries (x86_64, aarch64). \`SHA256SUMS\` is signed with the lol release key
(Ed25519, \`SHA256SUMS.sig\`); \`install.sh\` and \`lol update\` verify it. Build provenance:
\`gh attestation verify lol-linux-x86_64.gz --repo developerz-ai/lol\`.
${prev:+
**Full changelog**: https://github.com/developerz-ai/lol/compare/$prev...$tag}
NOTES
