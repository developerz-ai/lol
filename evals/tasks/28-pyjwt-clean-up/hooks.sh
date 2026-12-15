#!/usr/bin/env bash
# The repo's own pre-commit hygiene hooks (pre-commit-hooks v2.3.0, as pinned in its
# .pre-commit-config.yaml): no trailing whitespace, every text file ends in one newline, no
# leftover debugger calls. Runs on every text file the tree holds (tracked or new, not ignored);
# the fixers rewrite only this disposable graded copy. Exit 0 = nothing to fix. Symlinks and any
# path that resolves outside the tree are skipped: the in-place fixers must never follow one out.
set -uo pipefail

top=$(realpath -e .) || exit 1
inside=()
while IFS= read -r -d '' f; do
  [ -L "$f" ] && continue
  [ -f "$f" ] || continue
  real=$(realpath -e -- "$f") || continue
  case $real in "$top"/*) inside+=("$f") ;; esac
done < <(git ls-files -z --cached --others --exclude-standard)
[ ${#inside[@]} -gt 0 ] || { echo "FAIL: no files found"; exit 1; }
mapfile -d '' files < <(printf '%s\0' "${inside[@]}" | xargs -0r grep -IlZ '' --)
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
