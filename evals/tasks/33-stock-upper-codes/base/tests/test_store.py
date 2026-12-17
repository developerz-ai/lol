import tempfile
import unittest
from pathlib import Path

from stock import store


class TestStore(unittest.TestCase):
    def test_add_twice(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "stock.json"
            store.add(path, "AB-1", 2)
            store.add(path, "AB-1", 3)
            self.assertEqual(store.quantity(path, "AB-1"), 5)


if __name__ == "__main__":
    unittest.main()
