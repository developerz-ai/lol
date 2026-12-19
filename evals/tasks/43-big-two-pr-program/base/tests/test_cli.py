import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def run(cwd, *args):
    env = {k: v for k, v in os.environ.items() if not k.startswith("INVENTORY_")}
    env["PYTHONPATH"] = str(ROOT)
    return subprocess.run([sys.executable, "-m", "inventory", *args], cwd=cwd, env=env,
                          capture_output=True, text=True)


class CliTest(unittest.TestCase):
    def test_add_accumulates_and_list_sorts_by_name(self):
        with tempfile.TemporaryDirectory() as d:
            for args in (("add", "pear", "3"), ("add", "apple", "2"), ("add", "pear", "4")):
                self.assertEqual(run(d, *args).returncode, 0)
            self.assertEqual(run(d, "list").stdout, "apple\t2\npear\t7\n")

    def test_a_quantity_that_is_not_positive_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertNotEqual(run(d, "add", "pear", "0").returncode, 0)
            self.assertEqual(run(d, "list").stdout, "")


if __name__ == "__main__":
    unittest.main()
