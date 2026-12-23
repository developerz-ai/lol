#!/usr/bin/env bash
# The nightly fuzz run (ci.yml's `fuzz` job; locally `bin/ci fuzz`): every libFuzzer target in
# tests/fuzz/ for --seconds each, 4 at a time, on a Clang ASan+UBSan build with LOL_FUZZ=ON; with
# --shard k/n the k-th of n parts of them, every n-th target.
#   ci/fuzz.sh [--seconds 300] [--jobs 4] [--shard 1/1]   (CC/CXX: Clang, e.g. clang-19 / clang++-19)
# Each target starts from its seed corpus (tests/fuzz/corpus/<name>, never written) and grows a
# copy in build/fuzz/corpus/<name>. A crash leaves its input in build/fuzz/crashes/<name>-crash-*:
# add it to the seed corpus with the fix, so every build replays it (ctest label fuzz).
# Exit codes: 0 no target crashed · 1 one did (each named) · 64 bad usage · other: the build failed
set -euo pipefail
cd "$(dirname "$0")/.."
usage() { echo "usage: ci/fuzz.sh [--seconds N] [--jobs N] [--shard K/N]" >&2; exit 64; }
seconds=300 jobs=4 shard=1/1
while (($#)); do
  case $1 in
    -h | --help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
    --seconds) seconds=${2:-}; shift ;;
    --jobs) jobs=${2:-}; shift ;;
    --shard) shard=${2:-}; shift ;;
    *) usage ;;
  esac
  shift
done
[[ $seconds =~ ^[1-9][0-9]*$ && $jobs =~ ^[1-9][0-9]*$ && $shard =~ ^([1-9][0-9]*)/([1-9][0-9]*)$ ]] || usage
part=${BASH_REMATCH[1]} parts=${BASH_REMATCH[2]}
((part <= parts)) || usage

export VCPKG_ROOT=${VCPKG_ROOT:-$HOME/.cache/lol-vcpkg}
[[ -x $VCPKG_ROOT/vcpkg ]] || bin/setup

names=()
for src in tests/fuzz/*.cpp; do
  name=$(basename "$src" .cpp)
  [[ $name == replay_main ]] || names+=("$name")
done
((${#names[@]} >= parts)) || { echo "fuzz: ${#names[@]} target(s) in tests/fuzz/ for $parts part(s)" >&2; exit 1; }
mine=()
for i in "${!names[@]}"; do ((i % parts != part - 1)) || mine+=("${names[i]}"); done
names=("${mine[@]}")

out=build/fuzz
cmake --preset asan -B "$out" -DLOL_FUZZ=ON
cmake --build "$out" --target "${names[@]/#/lol_fuzz_}"
rm -rf "$out/crashes"
mkdir -p "$out/crashes"
for name in "${names[@]}"; do mkdir -p "$out/corpus/$name"; done

# One target: its own log; the exit code is the verdict (libFuzzer exits non-zero on a crash).
export out seconds
fuzz_one() {
  "$out/lol_fuzz_$1" -max_total_time="$seconds" -artifact_prefix="$out/crashes/$1-" \
    "$out/corpus/$1" "tests/fuzz/corpus/$1" >"$out/$1.log" 2>&1 || echo "$1" >>"$out/crashed"
}
export -f fuzz_one
rm -f "$out/crashed"
# shellcheck disable=SC2016 # $1 is the inner shell's
printf '%s\n' "${names[@]}" | xargs -P "$jobs" -I{} bash -c 'fuzz_one "$1"' _ {}

if [[ -s $out/crashed ]]; then
  sort "$out/crashed" | while read -r name; do
    # No artifact: compgen exits 1, which pipefail and errexit would turn into a silent exit.
    found=$(compgen -G "$out/crashes/$name-*" | tr '\n' ' ' || true)
    echo "fuzz: $name crashed: ${found:-no input saved (see $out/$name.log)}" >&2
  done
  exit 1
fi
echo "fuzz: ${#names[@]} targets, ${seconds} s each: no crash"
