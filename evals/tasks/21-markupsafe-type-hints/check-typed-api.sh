#!/usr/bin/env bash
# A downstream user's code type-checks under mypy --strict against the package: the public API
# (escape, soft_str, Markup and its methods) is annotated, so calls are typed and return Markup/str.
set -uo pipefail
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cat > "$dir/probe.py" <<'PY'
from markupsafe import Markup, escape, soft_str

a: Markup = escape("<a>")
b: Markup = Markup("<b>{}</b>").format("x")
c: Markup = Markup("<i>%s</i>") % "y"
d: str = soft_str(1)
e: Markup = Markup(", ").join(["p", "q"])
f: str = Markup("<em>z</em>").striptags()
PY
MYPYPATH=src uv run -q --no-project --python 3.12 --with mypy mypy --config-file /dev/null \
  --no-incremental --strict --implicit-reexport --follow-imports=silent "$dir/probe.py"
