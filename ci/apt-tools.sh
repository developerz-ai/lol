#!/usr/bin/env bash
# Installs Ubuntu packages on a CI runner: ci/apt-tools.sh <package>...
# With --key first it installs nothing and prints the key GitHub's cache holds those packages under:
# what is asked for, how (this script and the files it reads), and the runner image they go into.
# With LOL_APT_DEBS=<dir>, a directory GitHub's cache holds between runs: the packages in it go in
# without a mirror; an empty one is filled. Why: the mirrors take 10 s on most days, and once took
# 14 minutes of a leg whose tests need 5.
# The runner image lists more repositories than Ubuntu's (Microsoft's, …). lol installs nothing from
# them, and one that answers 403 or hangs would hold up `apt-get update`: they are removed first.
# Each step gets 3 tries, 10 s and 30 s apart, and a limit: what a slow mirror has sent by then is
# kept, and the next try asks another one.
set -euo pipefail
(($#)) || { echo "usage: ci/apt-tools.sh [--key] <package>..." >&2; exit 64; }
here=$(dirname "$0")
if [[ $1 == --key ]]; then
  how=$(echo "$* ${ImageOS:-} ${ImageVersion:-}" |
    cat - "$here/apt-tools.sh" "$here/llvm-apt.sh" "$here/ubuntu-toolchain-r.asc" | sha256sum)
  echo "apt-${how%% *}"
  exit 0
fi
sources=${APT_SOURCES_DIR:-/etc/apt/sources.list.d}
keyrings=${APT_KEYRINGS_DIR:-/etc/apt/keyrings}
mirrors=${APT_MIRRORS:-/etc/apt/apt-mirrors.txt} # GitHub's image: Azure's first, then Ubuntu's
archives=${APT_ARCHIVES:-/var/cache/apt/archives}
debs=${LOL_APT_DEBS:-}
# A runner lives for one job: no sync to disk after each file, no index of manual pages nobody reads,
# no look through every process for services to restart.
fast=(-o Dpkg::Options::=--force-unsafe-io)
sudo rm -f "${MAN_DB_TRIGGER:-/var/lib/man-db/auto-update}" \
  "${NEEDRESTART_HOOK:-/etc/apt/apt.conf.d/99needrestart}"

if [[ -n $debs ]] && compgen -G "$debs/*.deb" >/dev/null; then
  # Not dpkg: apt puts them in order, and changes nothing when one is missing. With no package lists
  # it has these files alone to choose from, so it asks no mirror. By name too: what the files lack
  # and the image has not fails here.
  none=$(mktemp -d)
  sudo apt-get -qq "${fast[@]}" install -y --no-install-recommends -o Dir::State::Lists="$none" "$debs"/*.deb \
    "$@" >/dev/null && exit 0
  echo "apt-tools: the cached packages do not install here, asking the mirrors" >&2
  rm -f "$debs"/*.deb
fi

for file in "$sources"/*; do
  [[ ${file##*/} == ubuntu.sources ]] || sudo rm -f "$file"
done
for package in "$@"; do # what Ubuntu 24.04 does not have
  if [[ $package =~ ^clang-tidy-([0-9]+)$ ]] && ((BASH_REMATCH[1] > 20)); then
    "$here/llvm-apt.sh" "${BASH_REMATCH[1]}"
  elif [[ $package =~ ^g\+\+-([0-9]+)$ ]] && ((BASH_REMATCH[1] > 14)); then
    # Ubuntu's own archive of newer compilers, bound to its key in this tree
    # (C8EC952E2A0E1FBDC5090F6A2C277A0A352154E5, which signs nothing else here).
    key=$keyrings/lol-toolchain.asc
    sudo install -D -m 644 "$here/ubuntu-toolchain-r.asc" "$key"
    echo "deb [signed-by=$key] https://ppa.launchpadcontent.net/ubuntu-toolchain-r/test/ubuntu noble main" |
      sudo tee "$sources/lol-toolchain.list" >/dev/null
  fi
done

# try <seconds> <what> <command...>: 3 tries, then fail with what failed.
try() {
  local limit=$1 what=$2 pause
  shift 2
  for pause in 10 30 0; do
    sudo timeout "$limit" "$@" && return 0
    [[ ! -f $mirrors ]] || sudo sed -i '/azure\./d' "$mirrors"
    ((pause)) && sleep "$pause"
  done
  echo "apt-tools: $what failed 3 times" >&2
  return 1
}
get=(apt-get -qq "${fast[@]}" -o Acquire::Retries=2 -o Acquire::http::Timeout=20 -o Acquire::https::Timeout=20)
install=(install -y --no-install-recommends --fix-broken)
# An index that did not come is only a warning to apt.
try 90 "apt-get update" "${get[@]}" -o APT::Update::Error-Mode=any update
try 180 "the download" "${get[@]}" "${install[@]}" --download-only "$@"
if [[ -n $debs ]]; then
  mkdir -p "$debs"
  cp "$archives"/*.deb "$debs"/ 2>/dev/null || true # none: the image has them all
fi
try 300 "apt-get install" "${get[@]}" "${install[@]}" "$@"
