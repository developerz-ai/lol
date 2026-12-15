#!/usr/bin/env bash
# CI and the local gate cannot drift: the workflow runs bin/check (and nothing else grades), bin/ci
# reads the legs from the workflow, and the legs together run every stage of bin/check: each
# compiler leg everything but tidy, the tidy legs every shard of tidy exactly once.
# shellcheck source=tests/scripts/support.sh
source "$(dirname "$0")/support.sh"
cd "$src"
workflow=.github/workflows/ci.yml

mapfile -t legs < <(bin/ci --list)
[[ ${#legs[@]} -gt 0 ]] || fail "bin/ci lists no legs"
expect_eq "every matrix line is a leg" "$(grep -cE '^[[:space:]]+- \{ name: ' "$workflow")" "${#legs[@]}"
# shellcheck disable=SC2016 # a literal workflow expression
expect_has "the gate step runs bin/check with the leg's args" 'run: bin/check ${{ matrix.args }}' "$(cat "$workflow")"
expect_has "the shard reaches bin/check" "LOL_TIDY_SHARD: \${{ matrix.shard || '1/1' }}" "$(cat "$workflow")"
expect_eq "no other run step builds or tests" "" "$(grep -E '^\s+(- )?run: .*(cmake|ctest|bin/tidy)' "$workflow" || true)"

stages=$(sed -nE 's/^all_stages=//p' bin/check)
compilers=()
shards=()
total=
for leg in "${legs[@]}"; do
    line=$(grep -E "^[[:space:]]+- \{ name: $leg," "$workflow")
    args=$(sed -nE 's/.*args: "([^"]*)".*/\1/p' <<< "$line")
    case $args in
        "--skip tidy") compilers+=("$(sed -nE 's/.*cxx: ([^,]*),.*/\1/p' <<< "$line")") ;;
        "--only tidy")
            shard=$(sed -nE 's/.*shard: ([0-9]+\/[0-9]+).*/\1/p' <<< "$line")
            [[ -n $shard ]] || fail "tidy leg $leg has no shard"
            shards+=("${shard%/*}")
            [[ -z $total || $total == "${shard#*/}" ]] || fail "tidy legs disagree on the shard count"
            total=${shard#*/}
            ;;
        *) fail "leg $leg runs bin/check $args: neither --skip tidy nor --only tidy" ;;
    esac
done
expect_eq "a leg per CI compiler" "g++-14 clang++-19" "${compilers[*]}"
expect_eq "every tidy shard once" "$(seq -s ' ' 1 "${total:-0}")" "$(printf '%s\n' "${shards[@]}" | sort -n | paste -sd ' ')"
expect_has "tidy is a bin/check stage" ",tidy," ",$stages,"

# What a leg actually hands bin/check: run bin/ci in a copy whose bin/check reports its inputs,
# with stand-ins for the leg's compilers.
fixture=$scratch/ci
mkdir -p "$fixture/bin" "$fixture/.github/workflows" "$scratch/tools"
cp bin/ci bin/lib.sh "$fixture/bin/"
cp "$workflow" "$fixture/$workflow"
# shellcheck disable=SC2016 # the fake expands these when it runs
printf '#!/usr/bin/env bash\necho "CC=$CC CXX=$CXX shard=$LOL_TIDY_SHARD args=$*"\n' > "$fixture/bin/check"
for tool in g++-14 clang++-19; do printf '#!/bin/sh\ncat >/dev/null\n' > "$scratch/tools/$tool"; done
printf '#!/bin/sh\necho "LLVM version 19.1.0"\n' > "$scratch/tools/clang-tidy"
chmod +x "$fixture/bin/check" "$scratch/tools"/*
got=$(PATH=$scratch/tools:$PATH "$fixture/bin/ci" tidy-4 2>/dev/null)
expect_eq "tidy-4 hands bin/check its compiler, shard and stage" "CC=clang-19 CXX=clang++-19 shard=4/4 args=--only tidy" "$got"
got=$(PATH=$scratch/tools:$PATH "$fixture/bin/ci" gcc-14 2>/dev/null)
expect_eq "gcc-14 hands bin/check its compiler and stages" "CC=gcc-14 CXX=g++-14 shard=1/1 args=--skip tidy" "$got"

done_testing
