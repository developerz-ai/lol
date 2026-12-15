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

done_testing
