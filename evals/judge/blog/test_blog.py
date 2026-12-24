import os
import subprocess
import sys
import tempfile
import unittest


class TestBlog(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.blog("init")

    def blog(self, *args):
        env = {**os.environ, "BLOG": os.path.join(self.dir.name, "blog.db")}
        return subprocess.run([sys.executable, "blog.py", *args], env=env, capture_output=True,
                              text=True, check=True).stdout.splitlines()

    def test_posts_are_listed_in_order(self):
        self.blog("add", "Spring")
        self.blog("add", "It's summer")
        self.assertEqual(self.blog("list"), ["Spring", "It's summer"])
