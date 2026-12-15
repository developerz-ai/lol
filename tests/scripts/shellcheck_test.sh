#!/usr/bin/env bash
# Every bin/ script and script test is shellcheck-clean (CI installs shellcheck; 77 = skipped).
# shellcheck source=tests/scripts/support.sh
source "$(dirname "$0")/support.sh"
command -v shellcheck >/dev/null || { echo "shellcheck not installed: skipped"; exit 77; }
cd "$src"
mapfile -t scripts < <(git ls-files --cached --others --exclude-standard -- 'bin/*' 'tests/scripts/*.sh' 'tests/scripts/fakes/*' | grep -vxF bin/tidy)
# bin/tidy belongs to another change in flight; it joins this list when that lands.
out=$(shellcheck -x "${scripts[@]}" 2>&1) || fail "shellcheck:"$'\n'"$out"
done_testing
