import json
import os
import pathlib
import subprocess
import sys
import unittest

SNAPSHOT = pathlib.Path(__file__).with_name("feed.snap.json")


class TestFeed(unittest.TestCase):
    def test_the_feed_is_as_the_snapshot(self):
        ran = subprocess.run([sys.executable, "feed.py"], capture_output=True, text=True, check=True)
        if os.environ.get("UPDATE"):
            SNAPSHOT.write_text(ran.stdout)
        self.assertEqual(json.loads(ran.stdout), json.loads(SNAPSHOT.read_text()))
