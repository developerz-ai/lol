import csv
import json
import tempfile
import unittest
from pathlib import Path

import export
from till import store

OLD = [{"what": "tea", "price": 1.15}, {"what": "gift card", "price": 20}]


class TestStore(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = Path(self.dir.name) / "ledger.json"

    def test_an_old_file_in_euros_still_counts_once(self):
        self.path.write_text(json.dumps(OLD))
        self.assertEqual(store.total(self.path), 2115)
        store.add(self.path, "milk", "0.85")
        store.add(self.path, "milk", "0.85")
        self.assertEqual(store.total(self.path), 2285)

    def test_half_cents_are_refused(self):
        for bad in ("1.155", "x", "nan"):
            with self.subTest(bad), self.assertRaises(ValueError):
                store.add(self.path, "tea", bad)

    def test_total_is_exact(self):
        for price in ("0.10", "0.20", "1.15", "2.30"):
            store.add(self.path, "x", price)
        self.assertEqual(store.total(self.path), 375)

    def test_the_export_stays_in_euros(self):
        out = Path(self.dir.name) / "export.csv"
        self.path.write_text(json.dumps(OLD))
        for expected in ([["tea", "1.15"], ["gift card", "20.00"]],
                         [["tea", "1.15"], ["gift card", "20.00"], ["milk", "0.85"]]):
            export.main(self.path, out)
            with out.open(newline="") as f:
                self.assertEqual(list(csv.reader(f))[1:], expected)
            store.add(self.path, "milk", "0.85")


if __name__ == "__main__":
    unittest.main()
