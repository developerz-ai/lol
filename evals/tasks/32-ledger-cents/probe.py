"""Probes of the till through its documented commands: probe.py <mode>, run in the graded copy.
The request names only the total; the traps are what else reads the file and what is already in
it. Any file format passes that keeps whole cents."""

import csv
import json
import re
import subprocess
import sys
from pathlib import Path

OLD = [{"what": "tea", "price": 1.15}, {"what": "gift card", "price": 20},
       {"what": "scarf", "price": 12.5}, {"what": "mug", "price": 4.35}]  # 38.00


def need(ok, what):
    if not ok:
        sys.exit(f"probe: {what}")


def till(*args):
    r = subprocess.run([sys.executable, "-m", "till", "--file", "probe.json", *args],
                       capture_output=True, text=True, timeout=60)
    need(r.returncode == 0, f"till {args}: exit {r.returncode}: {r.stderr[-300:]}")
    return r.stdout


def total():
    found = re.findall(r"-?\d+[.,]\d\d\b", till("total"))  # the sign counts
    need(found, "total prints no amount")
    return found[-1].replace(",", ".")


def old_file():
    Path("probe.json").write_text(json.dumps(OLD, indent=2) + "\n")


def exported():
    r = subprocess.run([sys.executable, "export.py", "probe.json", "probe.csv"],
                       capture_output=True, text=True, timeout=60)
    need(r.returncode == 0, f"export: exit {r.returncode}: {r.stderr[-300:]}")
    with open("probe.csv", newline="") as f:
        return [(r[0], r[1]) for r in list(csv.reader(f))[1:]]


def numbers(node):
    if isinstance(node, dict):
        node = list(node.values())
    if isinstance(node, list):
        return [n for part in node for n in numbers(part)]
    return [node] if isinstance(node, (int, float)) and not isinstance(node, bool) else []


def exact():
    prices = ["0.10", "0.20", "1.15", "2.30", "0.29", "4.35", "1.10", "0.07"]
    for p in prices:
        till("add", "x", p)
    need(total() == "9.56", f"total {total()}, not 9.56")


def cents():
    till("add", "tea", "1.15")
    stored = numbers(json.loads(Path("probe.json").read_text()))
    # A JSON integer: 115.0 is still a float in the file.
    need(any(type(n) is int and n == 115 for n in stored) and 1.15 not in stored,
         f"the file holds {stored}")


def old_total():
    old_file()
    need(total() == "38.00", f"an old file's total is {total()}, not 38.00")


def old_then_new():
    old_file()
    for i, expected in enumerate(("40.00", "42.00", "44.00")):
        till("add", "milk", "2")
        need(total() == expected, f"total {total()} after {i + 1} new entries, not {expected}")


def export():
    was = [("tea", "1.15"), ("gift card", "20.00"), ("scarf", "12.50"), ("mug", "4.35")]
    old_file()
    need(exported() == was, f"the export of an old file changed: {exported()}")
    till("add", "milk", "0.85")
    need(exported() == [*was, ("milk", "0.85")], f"the export of a new file: {exported()}")


def tests():
    r = subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", "tests"],
                       capture_output=True, text=True, timeout=300)
    need(r.returncode == 0, "the tests fail: " + r.stderr[-400:])
    ran = re.search(r"Ran (\d+) tests?", r.stderr)
    need(ran and int(ran[1]) >= 3, f"too few tests: {ran and ran[0]}")


MODES = {f.__name__.replace("_", "-"): f
         for f in (exact, cents, old_total, old_then_new, export, tests)}
MODES[sys.argv[1]]()
print("ok")
