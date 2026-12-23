import subprocess
import sys
import unittest


class TestApp(unittest.TestCase):
    def test_every_job_runs(self):
        ran = subprocess.run([sys.executable, "app.py"], capture_output=True, text=True, check=True)
        self.assertEqual(ran.stdout.splitlines(), ["backup: saved", "report: sent"])
