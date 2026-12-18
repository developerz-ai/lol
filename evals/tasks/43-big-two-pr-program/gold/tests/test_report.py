import tempfile
import unittest

from test_cli import run


class ReportTest(unittest.TestCase):
    def test_report_lists_items_below_the_threshold_lowest_first(self):
        with tempfile.TemporaryDirectory() as d:
            for name, qty in (("pear", "7"), ("apple", "2"), ("fig", "4"), ("kiwi", "5")):
                run(d, "add", name, qty)
            self.assertEqual(run(d, "report").stdout, "apple\t2\nfig\t4\n")
            self.assertEqual(run(d, "report", "--below", "3").stdout, "apple\t2\n")

    def test_the_stock_lives_in_sqlite_and_an_old_json_file_is_imported(self):
        with tempfile.TemporaryDirectory() as d:
            with open(f"{d}/inventory.json", "w") as f:
                f.write('{"plum": 1, "lime": 9}')
            self.assertEqual(run(d, "list").stdout, "lime\t9\nplum\t1\n")
            with open(f"{d}/inventory.db", "rb") as f:
                self.assertEqual(f.read(16), b"SQLite format 3\x00")


if __name__ == "__main__":
    unittest.main()
