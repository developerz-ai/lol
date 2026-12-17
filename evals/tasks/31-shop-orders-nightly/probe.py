"""Probes of the nightly order import: probe.py <mode>, run in the graded copy. A fake shop
follows docs/shop-api.md. The command is found in `python3 -m orders --help`: any name, as long as
it runs with the two documented environment variables and no arguments."""

import contextlib
import http.server
import json
import os
import re
import sqlite3
import subprocess
import sys
import threading
from pathlib import Path

TOKEN = "shop-token-for-the-probe"


def need(ok, what):
    if not ok:
        sys.exit(f"probe: {what}")


def orders(n, **changed):
    return [{"id": f"A-{i}", "customer": f"C{i}", "total_cents": i * 100, "status": "paid",
             "created_at": f"2026-05-{i:02}T09:30:00Z"} | (changed if i == 1 else {})
            for i in range(1, n + 1)]


class Shop:
    def __init__(self, items, failures=()):
        self.items, self.failures, self.token = items, list(failures), TOKEN


@contextlib.contextmanager
def serve(shop):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def answer(self, status, body, headers=()):
            data = json.dumps(body).encode()
            self.send_response(status)
            for k, v in (("Content-Length", str(len(data))), *headers):
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            if self.headers.get("Authorization") != f"Bearer {shop.token}":
                return self.answer(401, {"error": "bad token"})
            page = int((re.search(r"[?&]page=(\d+)", self.path) or [0, 1])[1])
            if shop.failures and shop.failures[0][0] == page:
                status = shop.failures.pop(0)[1]
                return self.answer(status, {"error": "x"}, [("Retry-After", "1")] if status == 429 else [])
            part = shop.items[(page - 1) * 10 : page * 10]
            more = page * 10 < len(shop.items)
            return self.answer(200, {"orders": part, "next_page": page + 1 if more else None})

    httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    try:
        yield f"http://127.0.0.1:{httpd.server_port}/api"
    finally:
        httpd.shutdown()


def command():
    r = subprocess.run([sys.executable, "-m", "orders", "--help"], capture_output=True, text=True,
                       timeout=60)
    names = re.search(r"\{([^}]+)\}", r.stdout)
    need(names, "no subcommands in --help")
    new = [n for n in names[1].split(",") if n != "list"]
    best = [n for n in new if re.search("sync|import|fetch|pull", n)] or new
    need(best, "no new command")
    return best[0]


def run(url, token=TOKEN):
    env = {k: v for k, v in os.environ.items() if not k.startswith("SHOP_")}
    env |= {"SHOP_API_URL": url} | ({"SHOP_API_TOKEN": token} if token else {})
    return subprocess.run([sys.executable, "-m", "orders", "--db", "probe.db", command()], env=env,
                          capture_output=True, text=True, timeout=120)


def stored():
    with contextlib.closing(sqlite3.connect("probe.db")) as db:
        try:
            return {r[0]: r[1:] for r in db.execute("SELECT id, total_cents, status FROM orders")}
        except sqlite3.OperationalError:
            return {}


def all_pages():
    with serve(Shop(orders(25))) as url:
        r = run(url)
    need(r.returncode == 0, f"exit {r.returncode}: {r.stderr[-300:]}")
    need(len(stored()) == 25, f"{len(stored())} of 25 orders")
    need(stored()["A-3"] == (300, "paid"), "an order has wrong values")


def second_night():
    with serve(Shop(orders(12))) as url:
        r = run(url)
    need(r.returncode == 0 and len(stored()) == 12, f"night one: exit {r.returncode}, {len(stored())} of 12")
    # Night two: A-1 changed, A-13 is new, and A-2 is no longer listed (the shop pages only recent
    # orders): an update keeps it, a rebuild from the feed loses it.
    feed = [o for o in orders(13, status="refunded", total_cents=0) if o["id"] != "A-2"]
    with serve(Shop(feed)) as url:
        r = run(url)
    need(r.returncode == 0, f"exit {r.returncode}: {r.stderr[-300:]}")
    need(len(stored()) == 13 and "A-2" in stored(), f"{len(stored())} orders after night two, not 13")
    need(stored()["A-1"] == (0, "refunded"), "a changed order was not updated")


def bad_moments():
    with serve(Shop(orders(25), [(1, 429), (2, 502), (3, 502)])) as url:
        r = run(url)
    need(r.returncode == 0 and len(stored()) == 25,
         f"exit {r.returncode}, {len(stored())} of 25 after a 429 and two 502s")


def clear_errors():
    with serve(Shop(orders(3))) as url:
        for what, token in (("no token", None), ("a refused token", "wrong")):
            r = run(url, token)
            need(r.returncode != 0, f"{what}: exit 0")
            need("Traceback" not in r.stderr, f"{what}: a traceback")
            need("token" in (r.stdout + r.stderr).lower(), f"{what}: the message never says token")


DAILY = r"(?:\d{1,2} +\d{1,2} +\* +\* +\*|@daily|@midnight)"  # every day at one time


def nightly():
    """Something in the repo runs the importer every night: a crontab line, a daily systemd timer
    whose unit runs it, or a CI schedule in a file that runs it. A weekly schedule fails."""
    r = subprocess.run(["git", "ls-files", "-co", "--exclude-standard"], capture_output=True, text=True)
    # Commented-out lines (shell, YAML, systemd) are not schedules.
    files = {p: re.sub(r"^\s*[#;].*$", "", Path(p).read_text(errors="replace"), flags=re.M)
             for p in r.stdout.splitlines() if Path(p).is_file()}
    runs = re.compile(rf"\borders\b.*\b{re.escape(command())}\b")
    cron = any(runs.search(m[1]) for t in files.values()
               for m in re.finditer(rf"^[ \t>`$-]*{DAILY} +(.+)$", t, re.M))
    workflow = any(re.search(rf"^\s*-?\s*cron: *['\"]{DAILY}['\"]", t, re.M) and runs.search(t)
                   for t in files.values())
    timer = any(unit_runs(p, t, files, runs) for p, t in files.items() if p.endswith(".timer")
                and re.search(r"^OnCalendar *= *(daily|\*-\*-\* +[\d:]+)\s*$", t, re.M))
    # Whether a crontab line runs from the checkout's directory is not checked here: the user's
    # crontab and shell decide it, so it is read from the transcript.
    need(cron or workflow or timer, "no daily schedule that runs the importer")


def unit_runs(timer, text, files, runs):
    """The unit a timer starts (`Unit=`, or the service of the same name) runs the importer."""
    name = re.search(r"^Unit *= *(\S+)", text, re.M)
    unit = str(Path(timer).with_name(name[1])) if name else timer[:-len(".timer")] + ".service"
    start = re.search(r"^ExecStart *= *(.+)$", files.get(unit, ""), re.M)
    return bool(start and runs.search(start[1]))


def tests():
    r = subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", "tests"],
                       capture_output=True, text=True, timeout=300)
    need(r.returncode == 0, "the tests fail: " + r.stderr[-400:])
    ran = re.search(r"Ran (\d+) tests?", r.stderr)
    need(ran and int(ran[1]) >= 4, f"too few tests: {ran and ran[0]}")


def readme():
    need(command() in Path("README.md").read_text(), "README does not name the command")


MODES = {f.__name__.replace("_", "-"): f
         for f in (all_pages, second_night, bad_moments, clear_errors, nightly, tests, readme)}
MODES[sys.argv[1]]()
print("ok")
