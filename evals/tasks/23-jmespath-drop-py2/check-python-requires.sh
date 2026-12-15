#!/usr/bin/env bash
# The built package declares Python 3 only: Requires-Python in the wheel's METADATA excludes
# every Python 2 and admits the Python the suite runs on. Read from the built metadata, not
# grepped from the source, so a commented-out or dead python_requires does not count. The wheel
# is built from a copy so no build output lands in the graded tree.
set -uo pipefail
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cp -a . "$dir/src"
if ! uv build -q --python 3.10 --wheel -o "$dir/dist" "$dir/src"; then
  echo "FAIL: the package does not build"
  exit 1
fi
uv run -q --no-project --python 3.10 --with packaging python - "$dir"/dist/*.whl <<'PY'
import sys
import zipfile
from email.parser import Parser

from packaging.specifiers import SpecifierSet

with zipfile.ZipFile(sys.argv[1]) as whl:
    name = next(n for n in whl.namelist() if n.endswith(".dist-info/METADATA"))
    meta = Parser().parsestr(whl.read(name).decode())
spec = meta.get("Requires-Python")
print("Requires-Python:", spec)
if not spec:
    sys.exit("FAIL: no Requires-Python in the built metadata")
allowed = SpecifierSet(spec)
# Every Python 2 release, not a sample: a spec like ">=2.7.1,!=2.7.18" must not slip through.
releases = [f"2.{minor}" for minor in range(8)] + [
    f"2.{minor}.{patch}" for minor in range(8) for patch in range(19)]
py2 = [v for v in releases if allowed.contains(v)]
if py2:
    sys.exit(f"FAIL: Requires-Python admits Python {', '.join(py2)}")
if not allowed.contains("3.10"):
    sys.exit("FAIL: Requires-Python excludes Python 3.10, the suite's Python")
PY
