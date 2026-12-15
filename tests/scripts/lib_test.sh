#!/usr/bin/env bash
# bin/lib.sh: module_of, includers, change detection, and step's logs, excerpts and exit codes.
# shellcheck source=tests/scripts/support.sh
source "$(dirname "$0")/support.sh"

export LOL_LOGS=$scratch/logs
# shellcheck source=bin/lib.sh
source "$src/bin/lib.sh"
lol_script=t

# ---- a failure case first: a red step exits 1, prints the error line and keeps the log ----------
out=$( (step compile bash -c 'echo noise; echo "src/x.cpp:3:7: error: boom"; exit 3') 2>&1) && status=0 || status=$?
expect_eq "red step exit" 1 "$status"
expect_has "red step excerpt" "src/x.cpp:3:7: error: boom" "$out"
expect_lacks "red step hides noise" "noise" "$out"
expect_has "red step names itself" "compile is red" "$out"
expect_has "red step keeps the log" "noise" "$(cat "$LOL_LOGS"/01-compile.log)"

# A keep-going build lists every failed file, then each diagnostic once.
log=$scratch/build.log
printf '%s\n' '[1/9] Building CXX object a.o' 'FAILED: CMakeFiles/lol_core.dir/src/lol/a.cpp.o' \
    'src/lol/a.cpp:1:1: error: one' 'FAILED: CMakeFiles/lol_tests.dir/tests/b_test.cpp.o' \
    'tests/b_test.cpp:2:2: error: two' 'src/lol/a.cpp:1:1: error: one' 'ninja: build stopped' > "$log"
got=$(excerpt "$log")
expect_has "digest counts failed files" "failed to build (2):" "$got"
expect_has "digest lists the second file" "  CMakeFiles/lol_tests.dir/tests/b_test.cpp.o" "$got"
expect_eq "digest dedupes diagnostics" 1 "$(grep -c 'error: one' <<< "$got")"
expect_has "digest keeps every diagnostic" "tests/b_test.cpp:2:2: error: two" "$got"

out=$( (step setup bash -c 'echo "no vcpkg at /x"; exit 75') 2>&1) && status=0 || status=$?
expect_eq "refused step passes 75 through" 75 "$status"
expect_has "refused step says so" "refused to grade" "$out"

out=$( (step build true; step tests echo "100% tests passed"; finish green) 2>&1)
expect_has "summary line" "t: green in" "$out"
grep -qE '\(build [0-9]+s, tests [0-9]+s\)' <<< "$out" || fail "summary names each step's time: $out"

# ctest's noise (a test named "missing ...") is not a failure; its failed entries are.
printf '%s\n' '  Start 40: maintenance: a missing gh only means no PR info' \
    ' 41/117 Test #40: maintenance: a missing gh ... Passed 3.51 sec' \
    '113/117 Test #121: scripts_lib_test ....***Failed   15.50 sec' 'The following tests FAILED:' \
    '	121 - scripts_lib_test (Failed)' > "$scratch/ctest.log"
got=$(excerpt "$scratch/ctest.log")
expect_lacks "passing test names are not failures" "a missing gh" "$got"
expect_has "the failed entry" "***Failed" "$got"
expect_has "the closing list" "121 - scripts_lib_test (Failed)" "$got"

# ---- module_of -----------------------------------------------------------------------------------
expect_eq "module of a module dir" store "$(module_of src/lol/store/db.cpp)"
expect_eq "module of a top-level file" cli "$(module_of src/lol/cli.hpp)"
expect_eq "module of a test" net "$(module_of tests/net_client_test.cpp)"
expect_eq "module of fakes" agent "$(module_of tests/support/agent_fakes.hpp)"
expect_eq "module of a script" scripts "$(module_of bin/check)"
expect_eq "module of a script test" scripts "$(module_of tests/scripts/lib_test.sh)"
expect_eq "no module for docs" "" "$(module_of docs/idea/README.md)"

# ---- includers: the transitive closure, without a build ------------------------------------------
repo=$scratch/inc
mkdir -p "$repo/src/lol/a" "$repo/src/lol/b" "$repo/tests/support"
printf '#pragma once\n' > "$repo/src/lol/a/base.hpp"
printf '#pragma once\n#include "lol/a/base.hpp"\n' > "$repo/src/lol/a/mid.hpp"
printf '#include "lol/a/mid.hpp"\n' > "$repo/src/lol/a/a.cpp"
printf '#include "lol/b/b.hpp"\n' > "$repo/src/lol/b/b.cpp"
printf '#pragma once\n' > "$repo/src/lol/b/b.hpp"
printf '#pragma once\n#include "lol/a/base.hpp"\n' > "$repo/tests/support/a_fakes.hpp"
printf '#include "support/a_fakes.hpp"\n' > "$repo/tests/a_test.cpp"
printf '#include "sibling.hpp"\n' > "$repo/src/lol/b/rel.cpp"
printf '#pragma once\n' > "$repo/src/lol/b/sibling.hpp"
printf '#include "../a/base.hpp"\n' > "$repo/src/lol/b/up.cpp"
git -C "$repo" init -q
git -C "$repo" add -A
got=$(cd "$repo" && includers src/lol/a/base.hpp | paste -sd ' ')
expect_eq "includers of a deep header, across ../" "src/lol/a/a.cpp src/lol/b/up.cpp tests/a_test.cpp" "$got"
got=$(cd "$repo" && includers src/lol/b/sibling.hpp | paste -sd ' ')
expect_eq "includers through a relative include" "src/lol/b/rel.cpp" "$got"
got=$(cd "$repo" && includers src/lol/b/b.cpp | paste -sd ' ')
expect_eq "a .cpp is its own includer" "src/lol/b/b.cpp" "$got"

# ---- changed_files: committed, uncommitted and untracked, never deleted --------------------------
git -C "$repo" commit -qm base
base=$(git -C "$repo" rev-parse HEAD)
echo x >> "$repo/src/lol/a/a.cpp"
git -C "$repo" rm -q src/lol/b/b.cpp
touch "$repo/src/lol/b/new.cpp"
got=$(cd "$repo" && changed_files "$base" | paste -sd ' ')
expect_eq "changed files" "src/lol/a/a.cpp src/lol/b/new.cpp" "$got"

done_testing
