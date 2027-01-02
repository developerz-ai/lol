#!/bin/sh
# Installs lol, the coding agent CLI: curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
#
# Downloads the binary for this machine (Linux, or macOS on Apple silicon) from GitHub Releases,
# verifies the Ed25519 signature on SHA256SUMS (with OpenSSL 3, else with the ssh-keygen every Mac
# has; without either nothing is installed) and the binary's SHA-256, then installs it to
# ~/.local/bin/lol and runs `lol init` when on a terminal.
#
# Environment:
#   LOL_VERSION       tag to install, e.g. v0.1.0 (default: the latest release)
#   LOL_INSTALL_DIR   where lol goes (default: ~/.local/bin)
#   LOL_RELEASES_URL  releases base URL (default: https://github.com/developerz-ai/lol/releases)
#   LOL_SKIP_SIGNATURE=1  install where neither can check it, on the SHA-256 alone: that proves the
#                     download arrived intact, not who made it. Ignored where one of them can.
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
# The same key as ssh-keygen reads it.
ssh_pubkey='ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIJa7k2aok7MkgxjAxBCXvimo9gWErIuGDt6bUh735w9i'

say() { printf 'lol install: %s\n' "$*" >&2; }
die() {
    say "$*"
    exit 1
}
again="curl -fsSL https://developerz-ai.github.io/lol/install.sh |"

os=$(uname -s) arch=$(uname -m)
# A shell under Rosetta calls Apple silicon x86_64.
[ "$os" != Darwin ] || [ "$(sysctl -n sysctl.proc_translated 2>/dev/null)" != 1 ] || arch=arm64
case $os/$arch in
Linux/x86_64 | Linux/amd64) asset=lol-linux-x86_64.gz ;;
Linux/aarch64 | Linux/arm64) asset=lol-linux-aarch64.gz ;;
Darwin/arm64)
    asset=lol-macos-aarch64.gz
    macos=$(sw_vers -productVersion)
    [ "${macos%%.*}" -ge 15 ] || die "lol needs macOS 15 or newer (this is $macos); nothing was installed"
    ;;
*) die "no lol build for $os on $arch: there is one for Linux (x86_64, aarch64) and for macOS on Apple silicon; build from source: https://github.com/developerz-ai/lol" ;;
esac

if [ "$version" = latest ]; then
    base="$releases/latest/download"
else
    base="$releases/download/$version"
fi

# fetch URL FILE [curl's progress]: 22 where there is no such file, 23 where FILE cannot be written
# (a full disk), 1 for any other failure. A host that never answers costs seconds, not minutes.
if command -v curl >/dev/null 2>&1; then
    # Told by the status: at a 404 a Mac's curl exits 56, as it does for a connection that broke.
    fetch() {
        http=$(curl -fSL "${3:--s}" --proto '=https,file' --retry 3 --connect-timeout 15 \
            --speed-limit 1 --speed-time 60 -o "$2" -w '%{http_code}' "$1") && return 0
        case $?/$http in
        */404 | 37/*) return 22 ;; # 37: a file:// that is not there
        23/*) return 23 ;;
        *) return 1 ;;
        esac
    }
elif command -v wget >/dev/null 2>&1; then
    case $(wget --version 2>/dev/null) in # GNU's tries 20 times if nobody tells it, busybox's once
    *GNU*) get() { wget -q -T 60 --connect-timeout=15 -t 3 -O "$2" "$1"; } ;;
    *) get() { wget -q -T 60 -O "$2" "$1"; } ;;
    esac
    fetch() {
        get "$1" "$2" && return 0
        case $? in # GNU wget's; busybox ends with 1 whatever it was
        8) return 22 ;; # the server answered with an error
        3) return 23 ;;
        *) return 1 ;;
        esac
    }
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

# Runs a command for 10 seconds at most: macOS has no timeout(1). What waits holds no pipe of ours,
# so a $(...) around it ends with the command.
briefly() {
    "$@" &
    ran=$!
    (
        trap 'kill -9 "$!" 2>/dev/null; exit' TERM # or it would sleep on after the command
        sleep 10 &
        wait "$!" && kill -9 "$ran"
    ) >/dev/null 2>&1 &
    waits=$!
    code=0
    wait "$ran" || code=$?
    kill "$waits" 2>/dev/null || :
    return "$code"
}

# Ed25519 over a file: OpenSSL 3 checks it (1.1.1 has no command for it, nor has LibreSSL, which is
# a Mac's openssl), and so does OpenSSH 8.1 and newer, over a signature of its own kind.
openssl_version=$(openssl version 2>/dev/null) || openssl_version="no openssl command"
case $openssl_version in
"OpenSSL "[3-9]*) verify=openssl ;;
*)
    case $(ssh-keygen -Y verify 2>&1 </dev/null) in
    *namespace*) verify=ssh ;; # what it misses first; an older one does not know -Y
    *) verify=no ;;
    esac
    ;;
esac
# Nothing here can check the signature: says how to get what can, unless the user goes without.
unverifiable() {
    verify=no
    [ "${LOL_SKIP_SIGNATURE:-}" != 1 ] || return 0
    if command -v apk >/dev/null 2>&1; then
        how="apk add openssl"
    elif command -v apt-get >/dev/null 2>&1; then
        how="apt-get update && apt-get install -y openssl"
    elif command -v dnf >/dev/null 2>&1; then
        how="dnf install -y openssl"
    elif command -v brew >/dev/null 2>&1; then
        how="brew install openssl"
    else
        how="install OpenSSL 3 or newer with your package manager"
    fi
    say "needs OpenSSL 3 to verify who signed the release (found: $openssl_version)"
    case $how in
    brew* | install*) say "$how" ;;
    *) if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null 2>&1; then
        say "run: sudo sh -c '$how'"
    else
        say "as root: $how"
    fi ;;
    esac
    case $openssl_version in
    "OpenSSL "*) say "where that package is older than 3 as well, the distro has to be upgraded first" ;;
    esac
    say "then run this again. Only where OpenSSL 3 cannot be had: LOL_SKIP_SIGNATURE=1 installs unverified"
    die "nothing was installed"
}
[ "$verify" != no ] || unverifiable

# $1 as one word of a command we print: quoted when sh would take it apart.
word() {
    case $1 in
    *[!A-Za-z0-9/._+@%:,=-]*) ;;
    *)
        printf %s "$1"
        return
        ;;
    esac
    q="'" rest=$1 quoted=''
    while part=${rest%%"$q"*} && [ "$part" != "$rest" ]; do
        quoted="$quoted$part'\\''"
        rest=${rest#*"$q"}
    done
    printf "'%s'" "$quoted$rest"
}

# Another user who can rename entries in a dir on the way (it is theirs, or group/others-writable
# without the sticky bit) could swap the verified bytes before they run or land. A group's members
# cannot be known for sure (NSS may list only some accounts), so group-writable counts too, but for
# one case: below $HOME, the group that Debian, Ubuntu and Fedora make for each user alone. It has
# the user's name and no other member, and with it a umask of 002 leaves ~/.local at 0775.
uid=$(id -u)
own_group=''
if [ "$(id -gn 2>/dev/null)" = "$(id -un)" ] && group=$(getent group "$(id -g)" 2>/dev/null); then
    case ${group##*:} in '' | "$(id -un)") own_group=$(id -g) ;; esac
fi
home=$(cd -P "${HOME:-/nonexistent}" 2>/dev/null && pwd -P) || home=/nonexistent
in_home() { case $1/ in "$home"/*) ;; *) return 1 ;; esac }
# Prints the dir's real path (symlinks resolved) when every dir from it up to / is trusted: the
# caller uses only that path from then on, never the one it was given. Else it prints what is not:
# exit 1, the outermost of the user's own dirs that others can write (what is below it can still be
# swapped, so only the next run can tell what it is); exit 2, a dir that is not theirs.
# It changes no permission: a dir may be shared on purpose, and that is the user's to end.
trusted_dir() {
    real=$(cd -P "$1" 2>/dev/null && pwd -P) || {
        printf '%s\n' "$1"
        return 2
    }
    dir=$real open=''
    while :; do
        # shellcheck disable=SC2046 # split on purpose: mode, links, uid, gid, ...
        set -- $(ls -ldn "$dir")
        writable=no
        case $1 in
        ?????????[tT]*) ;;
        ????????w*) writable=yes ;;
        ?????w*+) writable=yes ;; # an ACL: it may name anybody
        ?????w*) [ "$3/$4" = "$uid/$own_group" ] && in_home "$dir" || writable=yes ;;
        esac
        if [ "$3" = "$uid" ]; then
            [ "$writable" = no ] || open=$dir
        elif [ "$3" != 0 ] || [ "$writable" = yes ]; then
            printf '%s\n' "$dir"
            return 2
        fi
        [ "$dir" != / ] || break
        dir=${dir%/*}
        dir=${dir:-/}
    done
    [ -z "$open" ] || {
        printf '%s\n' "$open"
        return 1
    }
    printf '%s\n' "$real"
}
# Refuses what trusted_dir printed ($2, its exit code is $1). $3 is the variable that picks another
# dir, $4 a value below $HOME that would do.
refuse() {
    fix="chmod go-w $(word "$2") and run this again, or "
    if [ "$1" -eq 2 ]; then
        [ -d "$2" ] || die "$2 is not a directory you can enter; nothing was installed"
        fix=''
    fi
    example=$4
    near=$home${4#\$HOME} # the dir it is made in, where it is not there yet
    while [ ! -d "$near" ]; do near=${near%/*}; near=${near:-/}; done
    trusted_dir "$near" >/dev/null || example='' # it would be refused as well
    say "another user can replace files in $2; nothing was installed"
    die "fix: ${fix}set $3 to a directory only you can write${example:+: $3=$example}"
}
staging=$(trusted_dir "${TMPDIR:-/tmp}") || refuse $? "$staging" TMPDIR "\$HOME"
yours=\$HOME/bin
[ -w "$home" ] || yours=/a/directory/you/can/write # a home that is mounted read-only
elsewhere="set LOL_INSTALL_DIR to a directory of yours: $again LOL_INSTALL_DIR=$yours sh"
# Made by us, made ours alone: a umask of 002 would leave it group-writable.
[ -d "$install_dir" ] || why=$( (umask 022 && mkdir -p "$install_dir") 2>&1) ||
    die "cannot create $install_dir (${why##*: }); fix: $elsewhere"
target=$(trusted_dir "$install_dir") ||
    refuse $? "$target" LOL_INSTALL_DIR "\$HOME/.local/bin"
# Before the download, not after it: sudo leaves a ~/.local/bin of root's behind.
[ -w "$target" ] || {
    fix="run this as root"
    ! in_home "$target" || fix="sudo chown $uid $(word "$target") && chmod u+w $(word "$target")"
    case $(LC_ALL=C touch "$target/.lol.$$" 2>&1) in # a name of its own: it changes no file
    *ead-only*) die "cannot write $target: its file system is read-only; fix: $elsewhere" ;;
    esac
    die "cannot write $target; fix: $fix, or $elsewhere"
}
# mv would put the file into it.
[ ! -d "$target/lol" ] || die "$target/lol is a directory; fix: move it away, or $elsewhere"

instead="or set TMPDIR to a directory of yours: $again TMPDIR=\$HOME sh"
tmp=$(mktemp -d "$staging/lol-install.XXXXXX") || die "cannot write $staging; fix: make room there, $instead"
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' HUP INT TERM

say "downloading $asset ($version)"
bar=-s
[ ! -t 2 ] || bar=-# # 8 MB on a slow line: show that it moves
full() { die "cannot write $1: is the disk full? it needs $2 MB there${3:+; free that, $3}"; }
failed() { # $1 the file, $2 what fetch ended with
    case $2 in
    22) die "there is no $base/$1; the versions there are, and their builds: $releases" ;;
    23) full "$staging" 30 "$instead" ;;
    *) die "download failed: $base/$1; check the network, or your proxy (https_proxy), then run this again" ;;
    esac
}
fetch "$base/$asset" "$tmp/$asset" "$bar" || failed "$asset" $?
fetch "$base/SHA256SUMS" "$tmp/SHA256SUMS" || failed SHA256SUMS $?

# Signature first: a checksum from the same release only proves the bytes arrived intact.
if [ "$verify" = ssh ]; then
    code=0
    fetch "$base/SHA256SUMS.sshsig" "$tmp/SHA256SUMS.sshsig" || code=$?
    case $code in
    0) ;;
    22) unverifiable ;; # a release before v1.4 has none
    *) failed SHA256SUMS.sshsig $code ;;
    esac
fi
unsigned="SHA256SUMS is not signed by the lol release key; nothing was installed"
if [ "$verify" = openssl ]; then
    fetch "$base/SHA256SUMS.sig" "$tmp/SHA256SUMS.sig" || failed SHA256SUMS.sig $?
    printf '%s\n' "$pubkey" >"$tmp/pubkey.pem"
    openssl pkeyutl -verify -pubin -inkey "$tmp/pubkey.pem" -rawin \
        -in "$tmp/SHA256SUMS" -sigfile "$tmp/SHA256SUMS.sig" >/dev/null 2>&1 ||
        die "$unsigned"
    say "signature ok"
elif [ "$verify" = ssh ]; then
    printf 'lol namespaces="lol-release" %s\n' "$ssh_pubkey" >"$tmp/signers"
    ssh-keygen -Y verify -f "$tmp/signers" -I lol -n lol-release -s "$tmp/SHA256SUMS.sshsig" \
        <"$tmp/SHA256SUMS" >/dev/null 2>&1 || die "$unsigned"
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
[ "$(sha256 "$tmp/$asset")" = "$want" ] || die "$asset checksum mismatch: it did not arrive whole; nothing was installed; run this again"

# Decompressed, checked and run (the version, `lol init`) only in our own 0700 dir under a trusted TMPDIR:
# nothing ever runs from the install dir, so what another user can do there cannot change what
# this script executes.
staged="$tmp/lol"
gzip -dc "$tmp/$asset" >"$staged" || full "$staging" 30 "$instead" # its bytes are the signed ones
chmod 0755 "$staged"
# A binary that hangs must not hang the installer.
installed=$(briefly "$staged" --version) ||
    die "the downloaded binary does not run on this machine; where $staging is mounted noexec, set TMPDIR to a directory of yours: $again TMPDIR=\$HOME sh"
# A pinned tag must get exactly that version, not an older signed release replayed in its place.
want_version="lol ${version#v}"
[ "$version" != latest ] || want_version="lol <version>"
case $version/$installed in # a pattern in a variable is none to zsh
latest/"lol "* | "$version/$want_version") ;;
*) die "the downloaded binary printed '$installed', want '$want_version'; nothing was installed" ;;
esac

# Copied beside the target, then renamed over it: atomic, and a running lol keeps its old inode.
copy=$(mktemp "$target/.lol.XXXXXX") || full "$install_dir" 20
todo='' # what is left for the user to do: said last, also after a Ctrl-C in lol init
trap 'rm -rf "$tmp"; rm -f "$copy"; [ -z "$todo" ] || say "$todo"' EXIT
{ cp "$staged" "$copy" && chmod 0755 "$copy" && mv -f "$copy" "$target/lol"; } ||
    full "$install_dir" 20
say "installed $installed to $install_dir/lol"

# PATH gets the checked real dir, never the name it was given: a link to it in a dir others can
# write could be pointed elsewhere later.
case ":$PATH:" in
*":$target:"*)
    # One of an earlier install, or of a package, may come before it there.
    first=$(command -v lol) || first=$target/lol
    # shellcheck disable=SC3013 # -ef: every sh there is has it, and POSIX since 2024
    [ "$first" -ef "$target/lol" ] ||
        todo="your shell still starts $first, as it comes before $target on PATH; fix: remove that one, or put $target first"
    ;;
*)
    reads='new shells' also='' found='' locked=''
    case ${SHELL:-} in
    */zsh) rc="${ZDOTDIR:-$HOME}/.zshrc" line="export PATH=\"$target:\$PATH\"" ;;
    */bash)
        rc="$HOME/.bashrc"
        # Terminal opens login shells: the first of these there is, and no other, is read.
        [ "$os" != Darwin ] || for rc in "$HOME/.bash_profile" "$HOME/.bash_login" "$HOME/.profile"; do
            [ ! -e "$rc" ] || break
        done
        line="export PATH=\"$target:\$PATH\""
        ;;
    */fish) rc="$HOME/.config/fish/config.fish" line="fish_add_path \"$target\"" ;;
    *)
        rc="$HOME/.profile" line="export PATH=\"$target:\$PATH\"" reads='new login shells'
        # No SHELL, as in a container: the bash that is started there reads ~/.bashrc alone.
        [ -n "${SHELL:-}" ] || [ ! -e "$HOME/.bashrc" ] || also="$HOME/.bashrc"
        ;;
    esac
    case $target in
    *[:\$\`\"\'\\]* | *"
"*)
        # A shell would expand or end the quotes on such a name, and a `:` splits it into two
        # PATH entries, the second one relative.
        todo="add $target to your PATH yourself: its name has a character a shell would expand"
        ;;
    *)
        for rc in "$rc" ${also:+"$also"}; do
            # A read-only rc file (managed by a dotfiles tool) costs a hint, not the rest.
            if grep -qsF "$line" "$rc" ||
                { mkdir -p "$(dirname "$rc")" && printf '\n%s\n' "$line" >>"$rc"; } 2>/dev/null; then
                [ "$rc" != "$also" ] || reads='new shells'
                found="$reads find lol ($rc); for this one, run: $line"
            else
                locked="${locked:+$locked and }$rc"
            fi
        done
        if [ -z "$locked" ]; then
            todo=$found
        elif [ -n "$found" ]; then # the line stands last, to be copied
            todo="cannot write $locked: add the line to it yourself; $found"
        else
            todo="cannot write $locked: add this line to your shell's startup file yourself: $line"
        fi
        ;;
    esac
    ;;
esac

# `curl | sh` keeps stdin on the pipe, so ask the terminal directly.
if [ -t 1 ] && (: </dev/tty) 2>/dev/null; then
    "$staged" init </dev/tty || say "no provider yet: lol asks again when you start it"
else
    say "next: run lol in a project; it asks for a provider, or takes ANTHROPIC_API_KEY, OPENAI_API_KEY, OPENROUTER_API_KEY or ZAI_API_KEY from the environment"
fi
}

main "$@"
