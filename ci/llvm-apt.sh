#!/usr/bin/env bash
# Adds LLVM's own apt repository for one major: ci/llvm-apt.sh <major>, then apt-get install.
# Ubuntu 24.04 stops at LLVM 20, and clang-tidy 22 is 2.5 to 2.8 times as fast as 19 on a file of
# lol's: it does not match inside system headers. The repository's signing key is checked against
# the fingerprint below before apt trusts it, it is the only key in the file, and it signs this
# repository alone. A second run changes nothing.
set -euo pipefail
major=${1:-}
[[ $major =~ ^[0-9]+$ ]] || { echo "usage: ci/llvm-apt.sh <major>" >&2; exit 64; }
fingerprint=6084F3CF814B57C1CF12EFD515CF4D18AF4F7421
etc=${APT_ETC_DIR:-/etc/apt}
# shellcheck source=/dev/null
codename=$(. "${OS_RELEASE:-/etc/os-release}" && echo "${UBUNTU_CODENAME:-$VERSION_CODENAME}")
suite=llvm-toolchain-$codename-$major
key=$etc/keyrings/lol-llvm.asc
list=$etc/sources.list.d/lol-llvm-$major.list
entry="deb [signed-by=$key] https://apt.llvm.org/$codename/ $suite main"

# A small container has none, and without it no key can be checked.
if ! command -v gpg >/dev/null; then
  { sudo apt-get update && sudo apt-get install -y gnupg; } >/dev/null || {
    echo "llvm-apt: gpg is missing and could not be installed: sudo apt-get install -y gnupg" >&2
    exit 1
  }
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# Every primary key in a file, one fingerprint a line: a second one would be trusted too.
primaries() {
  gpg --homedir "$tmp" --show-keys --with-colons "$1" 2>/dev/null |
    awk -F: '$1 == "pub" { primary = 1 } $1 == "fpr" && primary { print $10; primary = 0 }'
}

# The entries of a source file that apt reads: not a comment's, nor a stanza's that is switched off.
entries() {
  case $1 in
    *.sources) awk -v RS= -v off='(^|\n)enabled:[ \t]*(no|false|without|off|disable|0)[ \t]*(\n|$)' \
      'tolower($0) !~ off { print $0 "\n" }' "$1" ;;
    *) cat "$1" ;;
  esac 2>/dev/null | grep -v '^ *#'
}

if [[ -f $list && $(<"$list") == "$entry" && $(primaries "$key") == "$fingerprint" ]]; then exit 0; fi
for file in "$etc/sources.list" "$etc/sources.list.d"/*.{list,sources}; do
  # apt refuses one suite with two keys, and this one's is not known.
  if [[ $file != "$list" ]] && entries "$file" | grep -w -- "$suite" >/dev/null; then
    echo "llvm-apt: $file has $suite already, with a key this script did not check: if you trust it," \
      "run sudo apt-get install clang-tidy-$major, else remove it and run this again" >&2
    exit 1
  fi
done

# An entry for a suite that is not there makes every later `apt-get update` of this machine fail.
get() { curl -fsSL --retry 5 --retry-all-errors --max-time 60 "https://apt.llvm.org/$1" -o "$2"; }
if ! get "$codename/dists/$suite/Release" "$tmp/release"; then
  echo "llvm-apt: apt.llvm.org gives no $suite: nothing added" >&2
  exit 1
fi
get llvm-snapshot.gpg.key "$tmp/key.asc"
found=$(primaries "$tmp/key.asc")
if [[ $found != "$fingerprint" ]]; then
  echo "llvm-apt: apt.llvm.org's key is ${found:-unreadable}, not $fingerprint alone: nothing added" >&2
  exit 1
fi
sudo install -D -m 644 "$tmp/key.asc" "$key"
sudo mkdir -p "$etc/sources.list.d"
echo "$entry" | sudo tee "$list" >/dev/null
