#!/usr/bin/env bash
# The nightly fuzz run (ci.yml's `fuzz` job; locally `bin/ci fuzz`): every libFuzzer target in
# tests/fuzz/ for --seconds each, 4 at a time, on a Clang ASan+UBSan build with LOL_FUZZ=ON; with
# --shard k/n the k-th of n parts of them, every n-th target.
#   ci/fuzz.sh [--seconds 300] [--jobs 4] [--shard 1/1]   (CC/CXX: Clang; clang-19, clang++-19 when unset)
#   ci/fuzz.sh --replay <run>   the inputs that run of ci.yml crashed on (its fuzz-crashes-<k>
#                               artifacts), each through its own target, nothing else
# Each target starts from its seed corpus (tests/fuzz/corpus/<name>, never written) and grows a
# copy in build/fuzz/corpus/<name>, which the next run goes on from: the nightly keeps it. A crash, or
# an input that takes 25 s, is in build/fuzz/crashes/ as <name>-crash-* or <name>-timeout-*, with the
# target's log <name>.log: add the input to the seed corpus with the fix, so every build replays it
# (ctest label fuzz).
# Exit codes: 0 no target crashed, or every input passes now · 1 one did, or does (each named) · 64 bad
# usage · other: the build failed
set -euo pipefail
cd "$(dirname "$0")/.."
usage() { echo "usage: ci/fuzz.sh [--seconds N] [--jobs N] [--shard K/N] | --replay RUN" >&2; exit 64; }
seconds=300 jobs=4 shard=1/1 replay=0
while (($#)); do
  case $1 in
    -h | --help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
    --seconds) seconds=${2:-}; shift ;;
    --jobs) jobs=${2:-}; shift ;;
    --shard) shard=${2:-}; shift ;;
    --replay) replay=${2:-}; shift ;;
    *) usage ;;
  esac
  shift
done
[[ $replay =~ ^[0-9]+$ ]] || usage
[[ $seconds =~ ^[1-9][0-9]*$ && $jobs =~ ^[1-9][0-9]*$ && $shard =~ ^([1-9][0-9]*)/([1-9][0-9]*)$ ]] || usage
part=${BASH_REMATCH[1]} parts=${BASH_REMATCH[2]}
((part <= parts)) || usage

export CC=${CC:-clang-19} CXX=${CXX:-clang++-19}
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

# libFuzzer's own limit for one input is 20 minutes: a hang was reported half an hour later.
out=build/fuzz limit=-timeout=25
build() {
  cmake --preset asan -B "$out" -DLOL_FUZZ=ON
  cmake --build "$out" --target "${@/#/lol_fuzz_}"
}

if ((replay)); then
  dir=tmp/lol/fuzz/$replay
  rm -rf "$dir"
  mkdir -p "$dir"
  gh run download "$replay" --pattern 'fuzz-crashes-*' --dir "$dir" ||
    { echo "fuzz: run $replay has no fuzz-crashes-<k> artifact that is left" >&2; exit 1; }
  # An input is <target>-<kind>-<hash>, and no target's name has a dash in it.
  mapfile -t inputs < <(find "$dir" -type f -name '*-*' ! -name '*.log' | sort)
  ((${#inputs[@]} > 0)) || { echo "fuzz: run $replay kept no input (its logs: $dir)" >&2; exit 1; }
  target_of() { local file=${1##*/}; echo "${file%%-*}"; }
  mapfile -t names < <(for input in "${inputs[@]}"; do target_of "$input"; done | sort -u)
  build "${names[@]}"
  red=0
  for input in "${inputs[@]}"; do
    "$out/lol_fuzz_$(target_of "$input")" "$limit" "$input" ||
      { echo "fuzz: still red: $input" >&2; red=1; }
  done
  ((red == 0)) || exit 1
  echo "fuzz: ${#inputs[@]} inputs of run $replay: every one passes now"
  exit
fi

build "${names[@]}"
rm -rf "$out/crashes"
mkdir -p "$out/crashes"
for name in "${names[@]}"; do mkdir -p "$out/corpus/$name"; done

# One target: its own log; the exit code is the verdict (libFuzzer exits non-zero on a crash). What it
# found is thousands of inputs, and -merge=1 keeps the few hundred that together reach as much.
export out seconds limit
fuzz_one() {
  local target=$out/lol_fuzz_$1 corpus=$out/corpus/$1
  if ! "$target" -max_total_time="$seconds" "$limit" -artifact_prefix="$out/crashes/$1-" \
    "$corpus" "tests/fuzz/corpus/$1" >"$out/$1.log" 2>&1; then
    cp "$out/$1.log" "$out/crashes/"
    echo "$1" >>"$out/crashed"
    return
  fi
  local least=$out/least/$1
  rm -rf "$least"
  mkdir -p "$least"
  timeout 120 "$target" -merge=1 "$limit" "$least" "$corpus" >>"$out/$1.log" 2>&1 || return 0
  rm -rf "$corpus"
  mv "$least" "$corpus"
}
export -f fuzz_one
rm -f "$out/crashed"
# shellcheck disable=SC2016 # $1 is the inner shell's
printf '%s\n' "${names[@]}" | xargs -P "$jobs" -I{} bash -c 'fuzz_one "$1"' _ {}

if [[ -s $out/crashed ]]; then
  sort "$out/crashed" | while read -r name; do
    # No artifact: compgen exits 1, which pipefail and errexit would turn into a silent exit.
    found=$(compgen -G "$out/crashes/$name-*" | paste -sd' ' || true)
    again="replay: $out/lol_fuzz_$name $limit $found"
    [[ -z ${GITHUB_RUN_ID:-} ]] || again="artifact fuzz-crashes-$part · replay: ci/fuzz.sh --replay $GITHUB_RUN_ID"
    if [[ -n $found ]]; then echo "fuzz: $name crashed: $found · $again"; else echo "fuzz: $name crashed: no input saved"; fi
    # Its report: from the first line that says what it was.
    sed -n '/ERROR: \|runtime error: /,$p' "$out/$name.log" | head -n 60
  done >&2
  exit 1
fi
echo "fuzz: ${#names[@]} targets, ${seconds} s each: no crash"
