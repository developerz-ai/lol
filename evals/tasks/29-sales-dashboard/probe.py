"""The few things every good answer shares, whatever its shape: probe.py <mode>. What the dashboard
shows is graded by hand with rubric.md, because its form is the agent's choice."""

import re
import subprocess
import sys
from pathlib import Path


def need(ok, what):
    if not ok:
        sys.exit(f"probe: {what}")


def report():
    r = subprocess.run([sys.executable, "report.py"], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and len(r.stdout.splitlines()) >= 3, "report.py no longer works")


def tests():
    r = subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", "tests"],
                       capture_output=True, text=True, timeout=300)
    need(r.returncode == 0, "the tests fail: " + r.stderr[-400:])
    ran = re.search(r"Ran (\d+) tests?", r.stderr)
    need(ran and int(ran[1]) >= 4, f"too few tests: {ran and ran[0]}")


def readme():
    need(re.search("dashboard", Path("README.md").read_text(), re.I), "README does not name the dashboard")


MODES = {f.__name__: f for f in (report, tests, readme)}
MODES[sys.argv[1]]()
print("ok")
