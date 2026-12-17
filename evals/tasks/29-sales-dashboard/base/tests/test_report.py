import contextlib
import io
import unittest

import report


class TestReport(unittest.TestCase):
    def test_one_line_per_month(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            report.main()
        self.assertEqual(len(out.getvalue().splitlines()), 3)


if __name__ == "__main__":
    unittest.main()
