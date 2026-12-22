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
    fetch() { curl -fSL "${3:--s}" --proto '=https,file' --retry 3 -o "$2" "$1"; }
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
# without the sticky bit) could swap the verified bytes before they run or land. A group's members
# cannot be known for sure (NSS may list only some accounts), so group-writable counts too.
uid=$(id -u)
home=$(cd -P "${HOME:-/nonexistent}" 2>/dev/null && pwd -P) || home=/nonexistent
in_home() { case $1/ in "$home"/*) ;; *) return 1 ;; esac }
# Prints the dir's real path (symlinks resolved) when every dir from it up to / is trusted: the
# caller uses only that path from then on, never the one it was given. Else prints the dir that
# is not, and fails. A dir of the user's own in $HOME is closed to others on the way, not refused:
# 0775 is what umask 002 makes. Outside $HOME a group may share it on purpose.
trusted_dir() {
    given=$1 closed='' bad=''
    real=$(cd -P "$given" 2>/dev/null && pwd -P) || {
        printf '%s\n' "$given"
        return 1
    }
    dir=$real
    while [ -z "$bad" ]; do
        # shellcheck disable=SC2046 # split on purpose: mode, links, uid, ...
        set -- $(ls -ldn "$dir")
        case $1 in
        ?????????[tT]*) ;;
        ?????w* | ????????w*)
            if [ "$3" = "$uid" ] && [ -z "$checked" ] && in_home "$dir" && chmod go-w "$dir" 2>/dev/null; then
                closed="$closed $dir"
            else
                bad=$dir
            fi
            ;;
        esac
        case $3 in 0 | "$uid") ;; *) bad=$dir ;; esac
        [ "$dir" != / ] || break
        dir=${dir%/*}
        dir=${dir:-/}
    done
    [ -z "$closed" ] || say "closed to other users, who could have replaced lol there (chmod go-w):$closed"
    if [ -n "$bad" ]; then
        printf '%s\n' "$bad"
        return 1
    fi
    if [ -n "$closed" ]; then # walked again: until now others could swap a dir under the walk
        checked=yes
        trusted_dir "$given"
        return
    fi
    printf '%s\n' "$real"
}
# Refuses the dir $1. $2 is the variable that picks another one, $3 a value that would do.
refuse() {
    [ -d "$1" ] || die "$1 is not a directory you can enter; nothing was installed"
    dir=$1 var=$2 example=$3
    case $home/.local/bin/ in "$dir"/*) example='' ;; esac # it would be refused as well
    # shellcheck disable=SC2046 # split on purpose: mode, links, uid, ...
    set -- $(ls -ldn "$dir")
    fix="chmod go-w $dir, or "
    [ "$3" = "$uid" ] || fix=''
    say "another user can replace files in $dir ($1, owner uid $3); nothing was installed"
    die "fix: ${fix}set $var to a directory only you can write${example:+: $var=$example}"
}
checked=''
staging=$(trusted_dir "${TMPDIR:-/tmp}") || refuse "$staging" TMPDIR "\$HOME"
# Made by us, made ours alone: a umask of 002 would leave it group-writable.
[ -d "$install_dir" ] || (umask 022 && mkdir -p "$install_dir") || die "cannot create $install_dir"
target=$(trusted_dir "$install_dir") ||
    refuse "$target" LOL_INSTALL_DIR "\$HOME/.local/bin"
# Before the download, not after it: sudo leaves a ~/.local/bin of root's behind.
[ -w "$target" ] || {
    fix="run this as root"
    ! in_home "$target" || fix="sudo chown $uid $target && chmod u+w $target"
    die "cannot write $target; fix: $fix, or set LOL_INSTALL_DIR to a directory of yours"
}

tmp=$(mktemp -d "$staging/lol-install.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM

say "downloading $asset ($version)"
bar=-s
[ ! -t 2 ] || bar=-# # 8 MB on a slow line: show that it moves
fetch "$base/$asset" "$tmp/$asset" "$bar" || die "download failed: $base/$asset"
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
todo='' # what is left for the user to do: said last, also after a Ctrl-C in lol init
trap 'rm -rf "$tmp"; rm -f "$copy"; [ -z "$todo" ] || say "$todo"' EXIT
{ cp "$staged" "$copy" && chmod 0755 "$copy" && mv -f "$copy" "$target/lol"; } ||
    die "cannot write $install_dir/lol"
say "installed $installed to $install_dir/lol"

# PATH gets the checked real dir, never the name it was given: a link to it in a dir others can
# write could be pointed elsewhere later.
case ":$PATH:" in
*":$target:"*) ;;
*)
    case ${SHELL:-} in
    */zsh) rc="$HOME/.zshrc" line="export PATH=\"$target:\$PATH\"" ;;
    */bash) rc="$HOME/.bashrc" line="export PATH=\"$target:\$PATH\"" ;;
    */fish) rc="$HOME/.config/fish/config.fish" line="fish_add_path \"$target\"" ;;
    *) rc="$HOME/.profile" line="export PATH=\"$target:\$PATH\"" ;;
    esac
    case $target in
    *[:\$\`\"\'\\]* | *"
"*)
        # A shell would expand or end the quotes on such a name, and a `:` splits it into two
        # PATH entries, the second one relative.
        todo="add $target to your PATH yourself: its name has a character a shell would expand"
        ;;
    *)
        # A read-only rc file (managed by a dotfiles tool) costs a hint, not the rest.
        if grep -qsF "$line" "$rc" ||
            { mkdir -p "$(dirname "$rc")" && printf '\n%s\n' "$line" >>"$rc"; } 2>/dev/null; then
            todo="new shells find lol ($rc); for this one, run: $line"
        else
            todo="cannot write $rc: add this line to your shell's startup file yourself: $line"
        fi
        ;;
    esac
    ;;
esac

# `curl | sh` keeps stdin on the pipe, so ask the terminal directly.
if [ -t 1 ] && (: </dev/tty) 2>/dev/null; then
    "$staged" init </dev/tty || say "lol init did not finish; run it any time: lol init"
fi
}

main "$@"
