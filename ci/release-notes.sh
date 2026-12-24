#!/bin/sh
# Release notes from the commits since the previous tag: ci/release-notes.sh <tag>  (prints markdown)
# What a user reads first comes first: Breaking (a `type!:` subject or a `BREAKING CHANGE:` footer),
# then what each PR says changes for them (the opening of its body's `## What changes for a user`
# section: GitHub's squash keeps the PR body in the commit), then features, fixes, performance, and every subject
# without a conventional type. Work on lol itself is last, under one heading. No commit is left out.
# With more than 3 such PRs the sections would bury the lists: then each is one line, which links it.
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

git log --no-merges --format='%s%x1f%b%x1e' "$range" | awk '
    # The opening of the section of a body that tells a user what changed, or "": under each
    # heading its first paragraph and its lists. Measurements and reasons after them stay in the
    # PR. A squash wraps lines at 72 columns and GitHub shows each break in a release, so a wrapped
    # line joins the one it continues. A fence ends at its own character, at least as many of them
    # and nothing behind; one the body never ends is ended here. Four spaces in, it is one only in a
    # list: elsewhere they make the line itself code.
    function for_user(body,    n, line, i, l, out, on, fence, indent, mark, rest_of, open, text, list) {
        n = split(body, line, "\n")
        for (i = 1; i <= n; i++) {
            l = line[i]
            sub(/\r$/, "", l)
            mark = rest_of = ""
            if (match(l, /^ *(````*|~~~~*)/)) {
                mark = substr(l, 1, RLENGTH)
                rest_of = substr(l, RLENGTH + 1)
                sub(/^ */, "", mark)
            }
            if (fence != "") {
                if (on) out = out "\n" l
                if (substr(mark, 1, 1) == substr(fence, 1, 1) && length(mark) >= length(fence) &&
                    rest_of ~ /^[ \t]*$/) fence = ""
                continue
            }
            if (l ~ /^ ? ? ?([-*+]|[0-9]+[.)]) /) list = 1
            else if (l ~ /^[^ \t]/) list = 0
            if (l ~ /^    / && !list) mark = ""
            if (mark != "" && !(mark ~ /^`/ && rest_of ~ /`/)) { # ```x``` in a line is no fence
                fence = mark
                indent = substr(l, 1, index(l, mark) - 1)
                open = 0
                if (on) out = out "\n" l
                continue
            }
            if (!on) {
                on = tolower(l) ~ /^## what (a user gets|change[sd]? for (a user|users|you))[ .:]*$/
                continue
            }
            if (l ~ /^(##? |---+$|\||Co-[Aa]uthored-[Bb]y: |BREAKING[ -]CHANGE: )/) break
            if (l ~ /^[ \t]*$/) { open = 0; out = out "\n"; continue }
            if (l ~ /^#/) { text = 0; open = 0; out = out "\n#" l; continue }
            if (l ~ /^ *([-*+]|[0-9]+[.)]) /) { text = 1; open = 1; out = out "\n" l; continue }
            if (open || l ~ /^ /) { sub(/^ +/, "", l); out = out (open ? " " : "\n  ") l; open = 1; continue }
            if (text) break
            text = 1; open = 1; out = out "\n" l
        }
        if (on && fence != "") {
            sub(/\n+$/, "", out)
            out = out "\n" indent fence
        }
        gsub(/^\n+|[ \n]+$/, "", out)
        gsub(/\n\n\n+/, "\n\n", out)
        return out
    }
    function print_section(title, section,    text) {
        text = told > 3 ? every[section] : rest[section]
        if (text != "") printf "## %s\n\n%s\n", title, text
    }
    BEGIN {
        RS = "\036"; FS = "\037"
        n = split("feat fix perf docs refactor build ci test chore style", names, " ")
        for (i = 1; i <= n; i++) known[names[i]] = 1
        # Scopes that are tooling of this repo, whatever the type: no user of lol sees them.
        n = split("scripts evals ci bench tests build deps plans site", names, " ")
        for (i = 1; i <= n; i++) tooling[names[i]] = 1
    }
    {
        subject = $1
        sub(/^\n+/, "", subject)
        if (subject == "") next
        type = scope = head = ""
        text = subject
        if (match(subject, /^[a-z]+(\([^)]*\))?!?: /)) {
            head = substr(subject, 1, RLENGTH)
            type = head
            sub(/[^a-z].*/, "", type)
            if (type in known) {
                text = substr(subject, RLENGTH + 1)
                if (match(head, /\(.*\)/)) scope = substr(head, RSTART + 1, RLENGTH - 2)
                if (scope != "") text = scope ": " text
            } else type = head = ""
        }
        inside = scope != ""
        n = split(scope, names, ",")
        for (i = 1; i <= n; i++) if (!(names[i] in tooling)) inside = 0
        broken = subject ~ /^[a-z]+(\([^)]*\))?!: / || $2 ~ /(^|\n)BREAKING[ -]CHANGE: /
        section = "inside"
        if (broken) section = "breaking"
        else if (type == "") section = "other"
        else if (!inside && (type == "feat" || type == "fix" || type == "perf")) section = type
        entry = "* " text "\n"
        every[section] = every[section] entry
        news = for_user($2)
        if (news != "") rest["news"] = rest["news"] (told++ ? "\n" : "") "### " text "\n\n" news "\n"
        if (news == "" || broken) rest[section] = rest[section] entry
    }
    END {
        print_section("Breaking", "breaking")
        print_section("What changed for you", "news")
        print_section("Features", "feat")
        print_section("Fixes", "fix")
        print_section("Performance", "perf")
        print_section("Other changes", "other")
        print_section("Under the hood", "inside")
    }'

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

Linux (x86_64 and aarch64, static) and macOS 15 or newer on Apple silicon. \`SHA256SUMS\` is signed
with the lol release key (Ed25519: \`SHA256SUMS.sig\` for OpenSSL, \`SHA256SUMS.sshsig\` for
ssh-keygen); \`install.sh\` and \`lol update\` verify it. Build provenance:
\`gh attestation verify lol-linux-x86_64.gz --repo developerz-ai/lol\`.
${prev:+
**Full changelog**: https://github.com/developerz-ai/lol/compare/$prev...$tag}
NOTES
