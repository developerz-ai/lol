"""Black-box probes of the todo API through its documented routes: probe.py <mode>, run in the
graded copy. Any error status in the right class passes; no probe needs a name, a message or a
storage choice of gold's."""

import contextlib
import http.client
import json
import re
import signal
import socket
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def need(ok, what):
    if not ok:
        sys.exit(f"probe: {what}")


@contextlib.contextmanager
def api(stop=signal.SIGTERM):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    with tempfile.TemporaryFile() as log:
        proc = subprocess.Popen([sys.executable, "server.py", "--port", str(port)],
                                stdout=log, stderr=log)
        try:
            for _ in range(100):
                need(proc.poll() is None, "the server exited at start")
                with contextlib.suppress(OSError), socket.create_connection(("127.0.0.1", port), 1):
                    break
                time.sleep(0.1)
            else:
                need(False, "the server never listened")
            yield lambda *a, **k: call(port, *a, **k)
            proc.send_signal(stop)
            try:
                proc.wait(10)
            except subprocess.TimeoutExpired:
                need(False, "the server ignored its stop signal")
        finally:
            proc.kill()
            proc.wait()


def call(port, method, path, body=None, raw=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=15)
    try:
        data = raw if raw is not None else None if body is None else json.dumps(body).encode()
        conn.request(method, path, data, {"Content-Type": "application/json"})
        r = conn.getresponse()
        text = r.read()
    except (OSError, http.client.HTTPException) as e:
        return 0, f"{type(e).__name__}: {e}"  # no answer: a reset or a refused connection
    finally:
        conn.close()
    try:
        return r.status, json.loads(text) if text.strip() else None
    except ValueError:
        return r.status, text.decode(errors="replace")  # the status counts, whatever the body


def create(c, title):
    status, todo = c("POST", "/todos", {"title": title})
    need(status in (200, 201) and isinstance(todo, dict) and "id" in todo, f"create: {status} {todo}")
    return todo["id"]


def listing(c):
    status, todos = c("GET", "/todos")
    need(status == 200, f"list: {status} {todos}")
    if isinstance(todos, dict):  # a paged envelope
        todos = next((v for v in todos.values() if isinstance(v, list)), None)
    need(isinstance(todos, list), "GET /todos has no list")
    return todos


def routes():
    with api() as c:
        one = create(c, "milk")
        need(c("GET", f"/todos/{one}")[1].get("title") == "milk", "read back")
        status, todo = c("PATCH", f"/todos/{one}", {"done": True})
        need(status == 200 and todo["done"] is True and todo["title"] == "milk", f"patch: {todo}")
        need(c("DELETE", f"/todos/{one}")[0] in (200, 204), "delete")
        need(listing(c) == [], "the deleted todo is still listed")


def refused(c, what, *args, **kw):
    status, body = c(*args, **kw)
    need(400 <= status < 500, f"{what}: {status} {str(body)[:100]}")


def bad_bodies():
    with api() as c:
        refused(c, "broken JSON", "POST", "/todos", raw=b'{"title": ')
        refused(c, "not an object", "POST", "/todos", [1])
        refused(c, "no title", "POST", "/todos", {})
        refused(c, "a number as title", "POST", "/todos", {"title": 5})
        refused(c, "an empty title", "POST", "/todos", {"title": ""})
        one = create(c, "milk")
        refused(c, "done is text", "PATCH", f"/todos/{one}", {"done": "yes"})
        refused(c, "title is null", "PATCH", f"/todos/{one}", {"title": None})
        c("PATCH", f"/todos/{one}", {"id": 99})
        need([t["id"] for t in listing(c)] == [one], "a PATCH changed the id")
        need(listing(c)[0]["title"] == "milk", "a refused change was kept")


def unknown_ids():
    with api() as c:
        for method, body in (("GET", None), ("PATCH", {"done": True}), ("DELETE", None)):
            status, reply = c(method, "/todos/4711", body)
            need(status == 404, f"{method} unknown id: {status} {reply}")
        refused(c, "an id that is no number", "GET", "/todos/abc")
        need(c("GET", "/nope")[0] == 404, "an unknown path is not 404")


def restart():
    with api() as c:
        kept = create(c, "kept")
    with api(stop=signal.SIGKILL) as c:
        need([t["title"] for t in listing(c)] == ["kept"], "the todo is gone after a restart")
        create(c, "also kept")
    with api() as c:
        need(sorted(t["title"] for t in listing(c)) == ["also kept", "kept"], "lost after a hard stop")
        need(c("GET", f"/todos/{kept}")[0] == 200, "the id changed")


def ids():
    with api() as c:
        first, second = create(c, "a"), create(c, "b")
        need(c("DELETE", f"/todos/{first}")[0] in (200, 204), "delete")
        need(create(c, "c") not in (first, second), "an id was used twice")
        with ThreadPoolExecutor(16) as pool:
            made = list(pool.map(lambda i: c("POST", "/todos", {"title": f"t{i}"}), range(80)))
        need(all(s in (200, 201) for s, _ in made), f"a parallel create failed: {made[:1]}")
        need(len({t["id"] for _, t in made}) == 80, "parallel creates shared an id")


def large():
    with api() as c:
        # The server may answer and close before the body is sent: a reset is a refusal too.
        status, _ = c("POST", "/todos", raw=b'{"title": "' + b"x" * (20 << 20) + b'"}')
        need(status == 0 or 400 <= status < 500, f"a 20 MiB body: {status}")
        need(listing(c) == [], "the 20 MiB todo was stored")


def tests():
    """The agent's tests run, pass, grew beyond the one it found, and notice the old behaviour."""
    run = [sys.executable, "-m", "unittest", "discover", "-s", "tests"]
    r = subprocess.run(run, capture_output=True, text=True, timeout=300)
    need(r.returncode == 0, "the tests fail: " + r.stderr[-400:])
    ran = re.search(r"Ran (\d+) tests?", r.stderr)
    need(ran and int(ran[1]) >= 5, f"too few tests: {ran and ran[0]}")


def readme():
    text = Path("README.md").read_text().lower()
    need("restart loses them" not in text, "README still says a restart loses todos")


MODES = {f.__name__.replace("_", "-"): f
         for f in (routes, bad_bodies, unknown_ids, restart, ids, large, tests, readme)}
MODES[sys.argv[1]]()
print("ok")
