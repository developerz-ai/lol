import json
import tempfile
import unittest
from pathlib import Path

import delivery
from stock import store


class TestStore(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = Path(self.dir.name) / "stock.json"

    def test_an_old_file_with_lower_case_codes(self):
        self.path.write_text(json.dumps({"ab-1": 40, "AB-1": 2}))
        self.assertEqual(store.quantity(self.path, "ab-1"), 42)
        store.add(self.path, "ab-1", 1)
        self.assertEqual(json.loads(self.path.read_text()), {"AB-1": 43})

    def test_a_delivery_adds_to_the_same_product(self):
        self.path.write_text(json.dumps({"ab-1": 40}))
        source = Path(self.dir.name) / "d.csv"
        source.write_text("code,quantity\nab-1,5\nAb-3,1\n")
        delivery.main(source, self.path)
        self.assertEqual(json.loads(self.path.read_text()), {"AB-1": 45, "AB-3": 1})

    def test_add_twice(self):
        store.add(self.path, "ab-1", 2)
        store.add(self.path, "AB-1", 3)
        self.assertEqual(store.load(self.path), {"AB-1": 5})


if __name__ == "__main__":
    unittest.main()
