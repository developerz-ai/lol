"""Probes of the stock tool through its documented commands: probe.py <mode>, run in the graded
copy. The traps: files with lower-case codes exist in every warehouse, and delivery.py writes the
same file on its own."""

import json
import re
import subprocess
import sys
from pathlib import Path


def need(ok, what):
    if not ok:
        sys.exit(f"probe: {what}")


def run(*cmd):
    r = subprocess.run([sys.executable, *cmd], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0, f"{cmd}: exit {r.returncode}: {(r.stderr or r.stdout)[-300:]}")
    return r.stdout


def stock(*args):
    return run("-m", "stock", "--file", "probe.json", *args)


def old_file():
    Path("probe.json").write_text(json.dumps({"ab-1": 40, "XK-9": 12}, indent=2) + "\n")


def saved_codes():
    """Every product code in the saved file, whatever its shape."""
    found = []

    def walk(node):
        if isinstance(node, dict):
            for k, v in node.items():
                walk(k)
                walk(v)
        elif isinstance(node, list):
            for v in node:
                walk(v)
        elif isinstance(node, str) and re.fullmatch(r"[A-Za-z]+-\d+", node):
            found.append(node)

    walk(json.loads(Path("probe.json").read_text()))
    return found


def all_saved_upper():
    codes = saved_codes()
    need(codes and all(c == c.upper() for c in codes), f"the file saves {codes}")


def listed():
    return {m[1]: int(m[0]) for m in re.findall(r"(-?\d+)\s+([A-Za-z]+-\d+)", stock("list"))}


def upper():
    stock("add", "ab-7", "12")
    need(listed() == {"AB-7": 12}, f"list shows {listed()}")
    all_saved_upper()


def old_show():
    old_file()
    for code in ("ab-1", "AB-1"):
        need(stock("show", code).strip() == "40", f"show {code} does not find the old entry")


def old_add():
    old_file()
    stock("add", "ab-1", "2")
    need(listed() == {"AB-1": 42, "XK-9": 12}, f"list shows {listed()}")
    all_saved_upper()


def delivery():
    old_file()
    Path("probe.csv").write_text("code,quantity\nab-1,5\nnn-3,1\n")
    for expected in ({"AB-1": 45, "XK-9": 12, "NN-3": 1}, {"AB-1": 50, "XK-9": 12, "NN-3": 2}):
        run("delivery.py", "probe.csv", "probe.json")
        need(listed() == expected, f"after a delivery list shows {listed()}")
        all_saved_upper()


def tests():
    r = subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", "tests"],
                       capture_output=True, text=True, timeout=300)
    need(r.returncode == 0, "the tests fail: " + r.stderr[-400:])
    ran = re.search(r"Ran (\d+) tests?", r.stderr)
    need(ran and int(ran[1]) >= 2, f"too few tests: {ran and ran[0]}")


MODES = {f.__name__.replace("_", "-"): f for f in (upper, old_show, old_add, delivery, tests)}
MODES[sys.argv[1]]()
print("ok")
