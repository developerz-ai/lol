# Sourced by the bench scripts. Builds the standalone harness into build/bench/ when its source
# is newer than the binary. CXX picks the compiler (CI sets g++-14 / clang++-19).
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
  cmake --preset release >/dev/null || return 1
  cmake --build --preset release >&2 || return 1
  echo build/release/lol
}
