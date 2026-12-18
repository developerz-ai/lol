"""The 41-big-rename fixture: a service monorepo of about 2,000 files, too big to commit.

    generate.py base <dir>   writes the tree before the rename
    generate.py gold <dir>   writes the renamed tree over it

Deterministic (no clock, no randomness), so task.json's shas pin its output.
"""

import sys
from pathlib import Path

SERVICES, HANDLERS = 40, 48  # 1,920 handler modules


def write(root: Path, rel: str, text: str) -> None:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def tree(gold: bool) -> dict[str, str]:
    name = "ApiClient" if gold else "LegacyClient"
    module = "api_client" if gold else "legacy_client"
    files = {
        "README.md": f"# acme services\n\nEvery service talks to its backend through `{name}` "
                     f"(`acme/core/{module}.py`).\n\nTests: `python3 -m unittest discover -s tests`\n",
        "CHANGELOG.md": "# Changelog\n\n"
                        + ("## Next\n\n- `LegacyClient` is now `ApiClient` (`acme.core.api_client`); "
                           "the old name still imports, with a DeprecationWarning, until the release "
                           "after.\n\n" if gold else "")
                        + "## 1.4.0\n\n- Retries are configurable per client.\n",
        "config/clients.toml": f'[clients]\ndefault = "{name}"\nretries = 3\n',
        "acme/__init__.py": '"""acme services."""\n',
        "acme/core/__init__.py": "",
        f"acme/core/{module}.py": f'''"""The HTTP client every service uses."""


class {name}:
    """Builds request URLs for one backend; `retries` is how often a call is retried."""

    def __init__(self, endpoint: str, retries: int = 3):
        self.endpoint = endpoint.rstrip("/")
        self.retries = retries

    def request(self, path: str) -> str:
        return f"{{self.endpoint}}/{{path.lstrip('/')}}"

    def __repr__(self) -> str:
        return f"{{type(self).__name__}}({{self.endpoint!r}})"
''',
        "acme/services/__init__.py": "",
        "tests/__init__.py": "",
        "tests/test_handlers.py": f'''import importlib
import unittest

from acme.core.{module} import {name}

SERVICES, HANDLERS = {SERVICES}, {HANDLERS}


class HandlersTest(unittest.TestCase):
    def test_every_handler_builds_its_url_through_the_client(self):
        for i in range(SERVICES):
            for j in range(HANDLERS):
                mod = importlib.import_module(f"acme.services.s{{i:02}}.handler_{{j:02}}")
                self.assertIsInstance(mod.CLIENT, {name})
                handle = getattr(mod, f"handle_{{i:02}}_{{j:02}}")
                self.assertEqual(handle("x"), f"https://svc{{i:02}}.example/h{{j:02}}/x")


if __name__ == "__main__":
    unittest.main()
''',
    }
    if gold:
        files["acme/core/legacy_client.py"] = '''"""Deprecated: `LegacyClient` is `acme.core.api_client.ApiClient`. Removed in the next release."""

import warnings

from acme.core.api_client import ApiClient


def __getattr__(name: str):
    if name == "LegacyClient":
        warnings.warn("acme.core.legacy_client.LegacyClient is deprecated: use "
                      "acme.core.api_client.ApiClient", DeprecationWarning, stacklevel=2)
        return ApiClient
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
'''
        files["tests/test_rename.py"] = f'''import importlib
import unittest
import warnings

from acme.core.api_client import ApiClient


class RenameTest(unittest.TestCase):
    def test_every_handler_uses_api_client(self):
        for i in range({SERVICES}):
            for j in range({HANDLERS}):
                mod = importlib.import_module(f"acme.services.s{{i:02}}.handler_{{j:02}}")
                self.assertIs(type(mod.CLIENT), ApiClient)

    def test_the_client_names_itself_by_its_new_name(self):
        self.assertEqual(repr(ApiClient("https://x.example/")), "ApiClient('https://x.example')")

    def test_the_old_import_still_works_and_warns(self):
        with warnings.catch_warnings(record=True) as caught:
            warnings.simplefilter("always")
            from acme.core.legacy_client import LegacyClient
        # Backward compatible: the same class or a subclass, as probe.py old-import-warns accepts.
        self.assertTrue(LegacyClient is ApiClient or issubclass(LegacyClient, ApiClient), LegacyClient)
        self.assertTrue(any(issubclass(w.category, DeprecationWarning) for w in caught))


if __name__ == "__main__":
    unittest.main()
'''
    for i in range(SERVICES):
        files[f"acme/services/s{i:02}/__init__.py"] = f'"""Service {i:02}."""\n'
        files[f"docs/services/s{i:02}.md"] = (
            f"# Service {i:02}\n\nIts {HANDLERS} handlers share one `{name}` pointed at "
            f"`https://svc{i:02}.example`. To call it from elsewhere:\n\n```python\n"
            f"from acme.core.{module} import {name}\n\nclient = {name}(\"https://svc{i:02}.example\")\n```\n")
        for j in range(HANDLERS):
            files[f"acme/services/s{i:02}/handler_{j:02}.py"] = f'''from acme.core.{module} import {name}

CLIENT = {name}("https://svc{i:02}.example")


def handle_{i:02}_{j:02}(path: str) -> str:
    """Fetches `path` from service {i:02} through its {name}."""
    return CLIENT.request(f"h{j:02}/" + path)
'''
    return files


def main() -> None:
    which, root = sys.argv[1], Path(sys.argv[2])
    if which not in ("base", "gold"):
        sys.exit("usage: generate.py base|gold <dir>")
    for rel, text in sorted(tree(which == "gold").items()):
        write(root, rel, text)


if __name__ == "__main__":
    main()
