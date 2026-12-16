#!/bin/sh
# Exit 1 unless $1 is a SemVer version lol releases: 0.1.0, 0.2.0-rc.1 (no build metadata).
# The tag filter in release.yml is a glob and lets more through.
set -eu

num='(0|[1-9][0-9]*)'
id="($num|[0-9]*[A-Za-z-][0-9A-Za-z-]*)" # a numeric identifier has no leading zero
[ "$(printf '%s\n' "$1" | wc -l)" -eq 1 ] && # grep matches line by line
    printf '%s\n' "$1" | grep -Eqx "$num\.$num\.$num(-$id(\.$id)*)?" || {
    echo "check-version: '$1' is not a version like 0.1.0 or 0.2.0-rc.1" >&2
    exit 1
}
