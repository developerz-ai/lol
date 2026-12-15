#!/usr/bin/env bash
# A downstream user's code type-checks under mypy --strict against the package: the public API
# (escape, soft_str, Markup and its methods) is annotated, so calls are typed and return Markup/str.
# assert_type pins the exact inferred type: a result typed Any (unannotated, or annotated Any) fails.
set -uo pipefail
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cat > "$dir/probe.py" <<'PY'
from typing import assert_type

from markupsafe import Markup, escape, soft_str

assert_type(escape("<a>"), Markup)
assert_type(Markup("<b>{}</b>").format("x"), Markup)
assert_type(Markup("<i>%s</i>") % "y", Markup)
assert_type(soft_str(1), str)
assert_type(Markup(", ").join(["p", "q"]), Markup)
assert_type(Markup("<em>z</em>").striptags(), str)
PY
MYPYPATH=src uv run -q --no-project --python 3.12 --with mypy mypy --config-file /dev/null \
  --no-incremental --strict --implicit-reexport --follow-imports=silent "$dir/probe.py"
