import unittest

import dashboard


class TestDashboard(unittest.TestCase):
    def test_the_page_sums_by_month_and_by_product(self):
        page = dashboard.page("sales.csv")
        for sum_ in ("1,025.50 €", "2026-09<td>430.50 €", "2026-10<td>379.25 €",
                     "2026-11<td>215.75 €", "coffee<td>590.25 €", "tea<td>360.25 €"):
            self.assertIn(sum_, page)


if __name__ == "__main__":
    unittest.main()
