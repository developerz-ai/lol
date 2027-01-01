#!/bin/sh
# install.sh and `lol update` from a published release, on a Mac as Apple ships it: only the system's
# PATH, so LibreSSL for openssl, bash 3.2 and no timeout(1). release.yml's verify-macos job runs it.
#   TAG=v1.5.0 PREV=v1.4.0 sh ci/verify-macos.sh
set -eu
: "${TAG:?the release to verify}" "${PREV:?the release before it}"
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
work=$(mktemp -d "${TMPDIR:-/tmp}/lol-verify.XXXXXX")
trap 'rm -rf "$work"' EXIT

install() { # $1 version, $2 home, $3 its installer
    mkdir -p "$2"
    HOME=$2 LOL_VERSION=$1 sh "$3" >"$work/install.out" 2>&1 || { cat "$work/install.out"; exit 1; }
    cat "$work/install.out"
    grep -q "signature ok" "$work/install.out"
    [ "$("$2/.local/bin/lol" -v)" = "lol ${1#v}" ]
}
up_to_date() { # $1 home; --pre: it is the newest release, and not yet the latest
    HOME=$1 "$1/.local/bin/lol" update --pre | tee "$work/update.out"
    grep -q "is up to date" "$work/update.out"
}

install "$TAG" "$work/new" install.sh
codesign --verify --strict "$work/new/.local/bin/lol"
up_to_date "$work/new"
# Its own: after a change of the key, the one of now refuses what the old key signed.
git show "$PREV:install.sh" >"$work/previous.sh"
install "$PREV" "$work/old" "$work/previous.sh"
HOME=$work/old "$work/old/.local/bin/lol" update --pre
[ "$("$work/old/.local/bin/lol" -v)" = "lol ${TAG#v}" ]
up_to_date "$work/old"
