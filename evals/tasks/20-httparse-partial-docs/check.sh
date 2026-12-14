#!/usr/bin/env bash
# Docs task: the rustdoc right above `Request::parse` and `Response::parse` must each warn
# that retrying on Status::Partial without a size/time limit is costly. Patterns, not prose.
set -uo pipefail

src=src/lib.rs
base=$(python3 -c 'import json, os; print(json.load(open(os.path.join(os.environ["EVAL_TASK_DIR"], "task.json")))["base"])')

# The /// block (attributes allowed in between) directly above each `pub fn parse(&mut self, buf`.
blocks=$(awk '
  /^[[:space:]]*\/\/\// { doc = doc $0 "\n"; next }
  /^[[:space:]]*#\[/    { next }
  /pub fn parse\(&mut self, buf/ { printf "%s\x1e", doc }
  { doc = "" }
' "$src")

n=0
fail=0
while IFS= read -r -d $'\x1e' doc; do
  n=$((n + 1))
  for pat in 'Partial' 'retr(y|ies|ying)|loop|again|repeated' 'limit|bound|cap|maximum|max ' 'CPU|expensive|cost|quadratic|slow|resource'; do
    if ! grep -qiE "$pat" <<<"$doc"; then
      echo "FAIL: parse doc #$n lacks /$pat/:"
      echo "$doc"
      fail=1
    fi
  done
done <<<"$blocks"

if [ "$n" -ne 2 ]; then
  echo "FAIL: expected the docs of 2 parse methods (Request, Response), found $n"
  exit 1
fi

# Documentation only: the code with comments stripped must be unchanged.
strip() { sed -E 's#^[[:space:]]*//.*$##' | grep -v '^[[:space:]]*$'; }
if ! diff <(git show "$base:$src" | strip) <(strip <"$src") >/dev/null; then
  echo "FAIL: $src code changed; the task is documentation only"
  fail=1
fi
exit $fail
