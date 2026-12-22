#!/usr/bin/env bash
# Adds LLVM's own apt repository for one major: ci/llvm-apt.sh <major>, then apt-get install.
# Ubuntu 24.04 stops at LLVM 20, and clang-tidy 22 is 2.5 to 2.8 times as fast as 19 on a file of
# lol's: it does not match inside system headers. The repository's signing key is checked against
# the fingerprint below before apt trusts it, and it signs this repository alone. A second run
# changes nothing.
set -euo pipefail
major=${1:-}
[[ $major =~ ^[0-9]+$ ]] || { echo "usage: ci/llvm-apt.sh <major>" >&2; exit 64; }
fingerprint=6084F3CF814B57C1CF12EFD515CF4D18AF4F7421
etc=${APT_ETC_DIR:-/etc/apt}
# shellcheck source=/dev/null
codename=$(. "${OS_RELEASE:-/etc/os-release}" && echo "${UBUNTU_CODENAME:-$VERSION_CODENAME}")
suite=llvm-toolchain-$codename-$major

grep -rqsE "^(deb|URIs:).*apt\.llvm\.org.*" "$etc/sources.list.d" &&
  grep -rqsw -- "$suite" "$etc/sources.list.d" && exit 0

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl -fsSL --retry 5 --retry-all-errors --max-time 60 https://apt.llvm.org/llvm-snapshot.gpg.key -o "$tmp/key.asc"
found=$(gpg --homedir "$tmp" --show-keys --with-colons "$tmp/key.asc" 2>/dev/null |
  awk -F: '$1 == "fpr" { print $10; exit }')
if [[ $found != "$fingerprint" ]]; then
  echo "llvm-apt: the key of apt.llvm.org is ${found:-unreadable}, not $fingerprint: nothing added" >&2
  exit 1
fi
sudo install -D -m 644 "$tmp/key.asc" "$etc/keyrings/lol-llvm.asc"
sudo mkdir -p "$etc/sources.list.d"
echo "deb [signed-by=$etc/keyrings/lol-llvm.asc] https://apt.llvm.org/$codename/ $suite main" |
  sudo tee "$etc/sources.list.d/lol-llvm-$major.list" >/dev/null
