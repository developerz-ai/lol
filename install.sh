#!/bin/sh
# Installs lol, the coding agent CLI: curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
#
# Downloads the static binary for this machine from GitHub Releases, verifies the Ed25519
# signature on SHA256SUMS (this needs OpenSSL 3; without it nothing is installed) and the
# binary's SHA-256, then installs it to ~/.local/bin/lol and runs `lol init` when on a terminal.
#
# Environment:
#   LOL_VERSION       tag to install, e.g. v0.1.0 (default: the latest release)
#   LOL_INSTALL_DIR   where lol goes (default: ~/.local/bin)
#   LOL_RELEASES_URL  releases base URL (default: https://github.com/developerz-ai/lol/releases)
#   LOL_SKIP_SIGNATURE=1  install without OpenSSL 3, on the SHA-256 alone: that proves the download
#                     arrived intact, not who made it. Ignored where OpenSSL 3 is installed.
set -eu

# Everything runs from main, called on the last line: `curl | sh` cut mid-way runs nothing.
main() {
releases=${LOL_RELEASES_URL:-https://github.com/developerz-ai/lol/releases}
version=${LOL_VERSION:-latest}
case $version in
latest | v*) ;;
*) version="v$version" ;; # 0.2.0 is the tag v0.2.0
esac
install_dir=${LOL_INSTALL_DIR:-${HOME:?HOME is not set}/.local/bin}

# The release signing key (src/lol/update/pubkey.hpp holds the same key, raw).
pubkey='-----BEGIN PUBLIC KEY-----
MCowBQYDK2VwAyEAlruTZqiTsySDGMDEEJe+Kaj2BYSsi4YO3ptSHvfnD2I=
-----END PUBLIC KEY-----'

say() { printf 'lol install: %s\n' "$*" >&2; }
die() {
    say "$*"
    exit 1
}

case $(uname -s) in
Linux) ;;
*) die "lol ships for Linux only for now (x86_64, aarch64); macOS comes after v1. Build from source: https://github.com/developerz-ai/lol" ;;
esac
case $(uname -m) in
x86_64 | amd64) target=linux-x86_64 ;;
aarch64 | arm64) target=linux-aarch64 ;;
*) die "no lol build for $(uname -m); build from source: https://github.com/developerz-ai/lol" ;;
esac
asset="lol-$target.gz"

if [ "$version" = latest ]; then
    base="$releases/latest/download"
else
    base="$releases/download/$version"
fi

if command -v curl >/dev/null 2>&1; then
    fetch() { curl -fsSL --proto '=https,file' --retry 3 -o "$2" "$1"; }
elif command -v wget >/dev/null 2>&1; then
    fetch() { wget -q -O "$2" "$1"; }
else
    die "needs curl or wget"
fi

if command -v sha256sum >/dev/null 2>&1; then
    sha256() { sha256sum "$1" | cut -d' ' -f1; }
elif command -v shasum >/dev/null 2>&1; then
    sha256() { shasum -a 256 "$1" | cut -d' ' -f1; }
else
    die "needs sha256sum or shasum"
fi
command -v gzip >/dev/null 2>&1 || die "needs gzip"
command -v timeout >/dev/null 2>&1 || die "needs timeout (coreutils or busybox)"

# Ed25519 over a file needs OpenSSL 3: 1.1.1 has no command that checks it, nor has LibreSSL.
openssl_version=$(openssl version 2>/dev/null) || openssl_version="no openssl command"
case $openssl_version in
"OpenSSL "[3-9]*) verify=yes ;;
*)
    verify=no
    if [ "${LOL_SKIP_SIGNATURE:-}" != 1 ]; then
        if command -v apk >/dev/null 2>&1; then
            get="apk add openssl"
        elif command -v apt-get >/dev/null 2>&1; then
            get="apt-get update && apt-get install -y openssl"
        elif command -v dnf >/dev/null 2>&1; then
            get="dnf install -y openssl"
        else
            get="install OpenSSL 3 or newer with your package manager"
        fi
        say "needs OpenSSL 3 to verify who signed the release (found: $openssl_version)"
        say "as root: $get"
        case $openssl_version in
        "OpenSSL "*) say "where that package is older than 3 as well, the distro has to be upgraded first" ;;
        esac
        say "then run this again. Only where OpenSSL 3 cannot be had: LOL_SKIP_SIGNATURE=1 installs unverified"
        die "nothing was installed"
    fi
    ;;
esac

# Another user who can rename entries in a dir on the way (it is theirs, or group/others-writable
# without the sticky bit) could swap the verified bytes before they run or land. Group-writable
# is fine only for the user's primary group when nobody else is in it (umask 002 distros), as
# far as getent can tell; without getent it is refused.
uid=$(id -u) gid=$(id -g) user=$(id -un)
exclusive_group=no
# Both lookups must answer, and the user database must hold the user: no answer proves nothing.
if command -v getent >/dev/null 2>&1 && group=$(getent group "$gid") && [ -n "$group" ] &&
    users=$(getent passwd) && [ -n "$users" ]; then
    case ${group##*:} in
    "" | "$user")
        seen=no others=no
        while IFS=: read -r name _ _ primary _; do
            if [ "$name" = "$user" ]; then
                seen=yes
            elif [ "$primary" = "$gid" ]; then
                others=yes
            fi
        done <<EOF
$users
EOF
        [ "$seen" = yes ] && [ "$others" = no ] && exclusive_group=yes
        ;;
    esac
fi
# Prints the dir's real path (symlinks resolved) when every dir from it up to / is trusted: the
# caller uses only that path from then on, never the one it was given.
trusted_dir() {
    dir=$(cd -P "$1" 2>/dev/null && pwd -P) || return 1
    real=$dir
    while :; do
        # shellcheck disable=SC2046 # split on purpose: mode, links, uid, gid, ...
        set -- $(ls -ldn "$dir")
        case $3 in 0 | "$uid") ;; *) return 1 ;; esac
        case $1 in
        ?????????[tT]*) ;;
        ????????w*) return 1 ;;
        ?????w*) [ "$4" = "$gid" ] && [ "$exclusive_group" = yes ] || return 1 ;;
        esac
        [ "$dir" = / ] && break
        dir=${dir%/*}
        dir=${dir:-/}
    done
    printf '%s\n' "$real"
}
staging=$(trusted_dir "${TMPDIR:-/tmp}") ||
    die "another user can replace files in ${TMPDIR:-/tmp} (or a dir above it); use one only you can write: TMPDIR=\$HOME/.cache"
mkdir -p "$install_dir" || die "cannot create $install_dir"
target=$(trusted_dir "$install_dir") ||
    die "another user can replace files in $install_dir (or a dir above it); use one only you can write: LOL_INSTALL_DIR=\$HOME/.local/bin"

tmp=$(mktemp -d "$staging/lol-install.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM

say "downloading $asset ($version)"
fetch "$base/$asset" "$tmp/$asset" || die "download failed: $base/$asset"
fetch "$base/SHA256SUMS" "$tmp/SHA256SUMS" || die "download failed: $base/SHA256SUMS"

# Signature first: a checksum from the same release only proves the bytes arrived intact.
if [ "$verify" = yes ]; then
    fetch "$base/SHA256SUMS.sig" "$tmp/SHA256SUMS.sig" || die "download failed: $base/SHA256SUMS.sig"
    printf '%s\n' "$pubkey" >"$tmp/pubkey.pem"
    openssl pkeyutl -verify -pubin -inkey "$tmp/pubkey.pem" -rawin \
        -in "$tmp/SHA256SUMS" -sigfile "$tmp/SHA256SUMS.sig" >/dev/null 2>&1 ||
        die "SHA256SUMS is not signed by the lol release key; nothing was installed"
    say "signature ok"
else
    say "WARNING: the release signature was NOT verified (LOL_SKIP_SIGNATURE=1): checking SHA-256 only"
fi

# Plain sh, no awk: "<sha256>  <name>" or "<sha256> *<name>" (binary mode).
want=
while read -r sum name; do
    if [ "$name" = "$asset" ] || [ "$name" = "*$asset" ]; then
        want=$sum
        break
    fi
done <"$tmp/SHA256SUMS"
[ -n "$want" ] || die "SHA256SUMS does not list $asset"
[ "$(sha256 "$tmp/$asset")" = "$want" ] || die "$asset checksum mismatch; nothing was installed"

# Decompressed, checked and run (the version, `lol init`) only in our own 0700 dir under a trusted TMPDIR:
# nothing ever runs from the install dir, so what another user can do there cannot change what
# this script executes.
staged="$tmp/lol"
gzip -dc "$tmp/$asset" >"$staged" || die "$asset does not decompress"
chmod 0755 "$staged"
# A binary that hangs must not hang the installer: TERM after 10 s, KILL 2 s later.
installed=$(timeout -k 2 10 "$staged" --version) ||
    die "the downloaded binary does not run on this machine (a TMPDIR mounted noexec stops it: set TMPDIR to a directory of yours)"
# A pinned tag must get exactly that version, not an older signed release replayed in its place.
case $version in
latest) want_version="lol *" ;;
*) want_version="lol ${version#v}" ;;
esac
# shellcheck disable=SC2254 # want_version is a pattern on purpose ("lol *" for latest)
case $installed in
$want_version) ;;
*) die "the downloaded binary printed '$installed', want '$want_version'; nothing was installed" ;;
esac

# Copied beside the target, then renamed over it: atomic, and a running lol keeps its old inode.
copy=$(mktemp "$target/.lol.XXXXXX") || die "cannot write $install_dir"
trap 'rm -rf "$tmp"; rm -f "$copy"' EXIT
{ cp "$staged" "$copy" && chmod 0755 "$copy" && mv -f "$copy" "$target/lol"; } ||
    die "cannot write $install_dir/lol"
say "installed $installed to $install_dir/lol"

case ":$PATH:" in
*":$install_dir:"*) ;;
*)
    case ${SHELL:-} in
    */zsh) rc="$HOME/.zshrc" line="export PATH=\"$install_dir:\$PATH\"" ;;
    */bash) rc="$HOME/.bashrc" line="export PATH=\"$install_dir:\$PATH\"" ;;
    */fish) rc="$HOME/.config/fish/config.fish" line="fish_add_path \"$install_dir\"" ;;
    *) rc="$HOME/.profile" line="export PATH=\"$install_dir:\$PATH\"" ;;
    esac
    if ! grep -qsF "$line" "$rc"; then
        # A read-only rc file (managed by a dotfiles tool) costs a hint, not the rest.
        if mkdir -p "$(dirname "$rc")" 2>/dev/null && { printf '\n%s\n' "$line" >>"$rc"; } 2>/dev/null; then
            say "added $install_dir to PATH in $rc (open a new shell, or: $line)"
        else
            say "cannot write $rc: add this line to your shell's startup file yourself: $line"
        fi
    fi
    ;;
esac

# `curl | sh` keeps stdin on the pipe, so ask the terminal directly.
if [ -t 1 ] && (: </dev/tty) 2>/dev/null; then
    "$staged" init </dev/tty || say "lol init did not finish; run it any time: lol init"
fi
}

main "$@"
