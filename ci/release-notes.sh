#!/bin/sh
# Release notes from conventional commits: ci/release-notes.sh <tag>  (prints markdown)
# Groups the subjects since the previous tag by type; other types and merges are left out.
set -eu
tag=${1:?usage: ci/release-notes.sh <tag>}
prev=$(git describe --tags --abbrev=0 "$tag^" 2>/dev/null || true)
range=${prev:+$prev..}$tag

subjects=$(git log --no-merges --format='%s' "$range")

section() { # <title> <type regex>
    lines=$(printf '%s\n' "$subjects" | grep -E "^($2)(\([^)]*\))?!?: " | sed -E 's/^[a-z]+(\(([^)]*)\))?!?: /* \2: /; s/^\* : /* /') || true
    [ -z "$lines" ] || printf '## %s\n\n%s\n\n' "$1" "$lines"
}

breaking=$(printf '%s\n' "$subjects" | grep -E '^[a-z]+(\([^)]*\))?!: ' | sed 's/^/* /') || true
[ -z "$breaking" ] || printf '## Breaking\n\n%s\n\n' "$breaking"
section Features feat
section Fixes fix
section Performance perf

cat <<NOTES
## Install

\`\`\`sh
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh   # or: lol update
\`\`\`

Static Linux binaries (x86_64, aarch64). \`SHA256SUMS\` is signed with the lol release key
(Ed25519, \`SHA256SUMS.sig\`); \`install.sh\` and \`lol update\` verify it. Build provenance:
\`gh attestation verify lol-linux-x86_64.gz --repo developerz-ai/lol\`.
${prev:+
**Full changelog**: https://github.com/developerz-ai/lol/compare/$prev...$tag}
NOTES
