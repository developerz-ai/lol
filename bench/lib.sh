# Sourced by the bench scripts. Builds the standalone harness into build/bench/ when its source
# is newer than the binary. CXX picks the compiler (CI sets g++-14 / clang++-19).
export VCPKG_ROOT=${VCPKG_ROOT:-$HOME/.cache/lol-vcpkg} # where bin/setup puts it
bench_out=build/bench
bench_harness="$bench_out/lol-bench"

build_harness() {
  mkdir -p "$bench_out"
  if [[ ! -x $bench_harness || bench/harness.cpp -nt $bench_harness ]]; then
    "${CXX:-c++}" -std=c++23 -O2 -Wall -Wextra -Wconversion -Wshadow -Werror -pthread \
      bench/harness.cpp -o "$bench_harness" -lutil
  fi
}

# The release binary, built when no --lol was given. Called in $(…), where set -e does not
# reach: every step returns its failure explicitly, so a red build never measures a stale binary.
build_release_lol() {
  build_release_target lol
}

# One target of the release preset (lol, or the lol_bench_kernels bench); prints its path.
build_release_target() {
  cmake --preset release >/dev/null || return 1
  cmake --build --preset release --target "$1" >&2 || return 1
  echo "build/release/$1"
}

# True for a fully static binary (the musl release build); false for a dynamic glibc one.
is_static() {
  local info
  info=$(file -L "$1") || return 1
  [[ $info == *"statically linked"* || $info == *"static-pie linked"* ]]
}

# The --ungraded value for `lol-bench compare` that leaves only the memory budgets graded
# (binary_mb, idle_rss_mb, stream_rss_mb): every other budget in $1 is a timing, reported only.
memory_ungraded() {
  python3 - "$1" <<'PY'
import json, sys
memory = {"binary_mb", "idle_rss_mb", "stream_rss_mb"}
names = sorted(set(json.load(open(sys.argv[1]))) - memory)
print(",".join(f"{n}:timing on a shared runner" for n in names))
PY
}
