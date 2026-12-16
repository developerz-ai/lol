import tempfile
import unittest
from pathlib import Path

from till import store


class TestStore(unittest.TestCase):
    def test_total(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "ledger.json"
            store.add(path, "tea", 2.5)
            store.add(path, "scarf", 12.5)
            self.assertEqual(store.total(path), 15)


if __name__ == "__main__":
    unittest.main()
