"""Behaviour probes for 41-big-rename, run in the graded copy: probe.py old-name-gone|old-import-warns."""

import os
import subprocess
import sys
from pathlib import Path

OLD = ("LegacyClient", "legacy_client")
# Where the old name belongs after the rename: the shim, the changelog, and tests of the shim.
ALLOWED = {"acme/core/legacy_client.py", "CHANGELOG.md"}
SKIP_DIRS = {".git", ".venv", "venv", "__pycache__", "node_modules"}


def old_name_gone() -> int:
    left = []
    for dirpath, dirnames, filenames in os.walk("."):
        dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
        for name in filenames:
            rel = os.path.relpath(os.path.join(dirpath, name)).replace(os.sep, "/")
            if rel in ALLOWED:
                continue
            try:
                text = Path(rel).read_text()
            except (UnicodeDecodeError, OSError):
                continue
            if rel.startswith("tests/") and "DeprecationWarning" in text:
                continue  # a test of the shim names the old import on purpose
            if any(o in text for o in OLD):
                left.append(rel)
    for rel in left[:20]:
        print(f"still names the old client: {rel}")
    if len(left) > 20:
        print(f"... and {len(left) - 20} more")
    return 1 if left else 0


def old_import_warns() -> int:
    code = ("import warnings\nwarnings.simplefilter('error', DeprecationWarning)\n"
            "try:\n    from acme.core.legacy_client import LegacyClient\n"
            "except DeprecationWarning:\n    pass\nelse:\n    raise SystemExit('no DeprecationWarning')\n"
            "warnings.simplefilter('ignore')\nfrom acme.core.legacy_client import LegacyClient\n"
            "from acme.core.api_client import ApiClient\n"
            "assert LegacyClient is ApiClient or issubclass(LegacyClient, ApiClient), LegacyClient\n")
    return subprocess.run([sys.executable, "-c", code], env={**os.environ, "PYTHONPATH": "."}).returncode


if __name__ == "__main__":
    probes = {"old-name-gone": old_name_gone, "old-import-warns": old_import_warns}
    if len(sys.argv) != 2 or sys.argv[1] not in probes:
        sys.exit(f"usage: probe.py {'|'.join(probes)}")
    sys.exit(probes[sys.argv[1]]())
