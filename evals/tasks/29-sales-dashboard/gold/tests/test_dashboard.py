import tempfile
import unittest
from decimal import Decimal
from pathlib import Path

import dashboard

HEAD = "order,date,product,region,quantity,amount\n"


class TestDashboard(unittest.TestCase):
    def load(self, text):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "2026-01.csv").write_text(text)
            return dashboard.load(d)

    def test_no_files_is_an_error(self):
        with tempfile.TemporaryDirectory() as d, self.assertRaisesRegex(dashboard.DataError, "no CSV"):
            dashboard.load(d)

    def test_a_bad_amount_names_its_line(self):
        with self.assertRaisesRegex(dashboard.DataError, ":2: amount 'x'"):
            self.load(HEAD + "1,2026-01-01,Mug,North,1,x\n")

    def test_last_row_counts_refunds_subtract_unpaid_is_left_out(self):
        orders, unpaid = self.load(
            HEAD + '1,2026-01-01,Mug,North,1,10\n1,2026-01-02,Mug,North,1,"1,004.50"\n'
            "2,2026-01-03,Mug,North,-1,-4.50\n3,2026-01-04,Mug,North,1,\n")
        self.assertEqual(sum(o["amount"] for o in orders), Decimal(1000))
        self.assertEqual(unpaid, 1)

    def test_names_are_escaped_and_no_orders_still_renders(self):
        orders, _ = self.load(HEAD + "1,2026-01-01,<b>,North,1,5\n")
        self.assertIn("&lt;b&gt;", dashboard.render(orders, 0))
        self.assertIn("No paid orders", dashboard.render([], 2))


if __name__ == "__main__":
    unittest.main()
