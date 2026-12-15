#!/usr/bin/env bash
# The repo's own pre-commit hygiene hooks (pre-commit-hooks v2.3.0, as pinned in its
# .pre-commit-config.yaml): no trailing whitespace, every text file ends in one newline, no
# leftover debugger calls. Runs on every text file the tree holds (tracked or new, not ignored);
# the fixers rewrite only this disposable graded copy. Exit 0 = nothing to fix.
set -uo pipefail

mapfile -d '' files < <(git ls-files -z --cached --others --exclude-standard | xargs -0 grep -IlZ '' --)
mapfile -d '' pys < <(printf '%s\0' "${files[@]}" | grep -zE '\.py$')
if [ ${#files[@]} -eq 0 ]; then
  echo "FAIL: no text files found"
  exit 1
fi

rc=0
trailing-whitespace-fixer "${files[@]}" || rc=1
end-of-file-fixer "${files[@]}" || rc=1
debug-statement-hook "${pys[@]}" || rc=1
[ $rc -eq 0 ] || git --no-pager diff --stat
exit $rc
