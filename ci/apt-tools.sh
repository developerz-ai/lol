#!/usr/bin/env bash
# Installs Ubuntu packages on a CI runner: ci/apt-tools.sh <package>...
# The runner image lists Microsoft's apt repositories, which lol never installs from and which
# answer 403 now and then: that fails `apt-get update` for nothing, so they are removed first.
# Each apt-get step gets 3 tries, 10 s and 30 s apart: the archive mirrors drop requests too.
set -euo pipefail
(($#)) || { echo "usage: ci/apt-tools.sh <package>..." >&2; exit 64; }
sources=${APT_SOURCES_DIR:-/etc/apt/sources.list.d}

for file in "$sources"/*.list "$sources"/*.sources; do
  [[ -f $file ]] && grep -q 'packages\.microsoft\.com' "$file" && sudo rm -f "$file"
done

# try <what> <command...>: 3 tries, then fail with what failed.
try() {
  local what=$1 pause
  shift
  for pause in 10 30 0; do
    "$@" && return 0
    ((pause)) && sleep "$pause"
  done
  echo "apt-tools: $what failed 3 times" >&2
  return 1
}
try "apt-get update" sudo apt-get update -qq
try "apt-get install" sudo apt-get install -y -qq --no-install-recommends "$@"
