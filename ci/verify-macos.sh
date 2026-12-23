#!/bin/sh
# install.sh and `lol update` from a published release, on a Mac as Apple ships it: only the system's
# PATH, so LibreSSL for openssl, bash 3.2 and no timeout(1). release.yml's verify-macos job runs it.
#   TAG=v1.4.0 PREV=v1.3.0 sh ci/verify-macos.sh   (PREV empty: no earlier release with a Mac build)
set -eu
: "${TAG:?the release to verify}"
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
work=$(mktemp -d "${TMPDIR:-/tmp}/lol-verify.XXXXXX")
trap 'rm -rf "$work"' EXIT

install() { # $1 version, $2 home
    mkdir -p "$2"
    HOME=$2 LOL_VERSION=$1 sh install.sh >"$work/install.out" 2>&1 || { cat "$work/install.out"; exit 1; }
    cat "$work/install.out"
    grep -q "signature ok" "$work/install.out"
    [ "$("$2/.local/bin/lol" -v)" = "lol ${1#v}" ]
}
up_to_date() { # $1 home
    # shellcheck disable=SC2086 # a flag or nothing
    HOME=$1 "$1/.local/bin/lol" update $pre | tee "$work/update.out"
    grep -q "is up to date" "$work/update.out"
}

case $TAG in *-*) pre=--pre ;; *) pre='' ;; esac
install "$TAG" "$work/new"
codesign --verify --strict "$work/new/.local/bin/lol"
up_to_date "$work/new"
if [ -z "${PREV:-}" ]; then
    echo "no earlier release to update from"
    exit 0
fi
install "$PREV" "$work/old"
# shellcheck disable=SC2086 # a flag or nothing
HOME=$work/old "$work/old/.local/bin/lol" update $pre
[ "$("$work/old/.local/bin/lol" -v)" = "lol ${TAG#v}" ]
up_to_date "$work/old"
