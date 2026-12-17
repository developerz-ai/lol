import argparse
import json
import re
import signal
import sqlite3
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MAX_BODY = 64 * 1024
MAX_TITLE = 1000


class ApiError(Exception):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status


class Store:
    """Todos in SQLite. One connection behind a lock: the server answers on many threads."""

    def __init__(self, path):
        self.lock = threading.Lock()
        self.db = sqlite3.connect(path, check_same_thread=False)
        with self.lock, self.db:
            self.db.execute("CREATE TABLE IF NOT EXISTS todos (id INTEGER PRIMARY KEY "
                            "AUTOINCREMENT, title TEXT NOT NULL, done INTEGER NOT NULL DEFAULT 0)")

    @staticmethod
    def _todo(row):
        if row is None:
            raise ApiError(404, "no such todo")
        return {"id": row[0], "title": row[1], "done": bool(row[2])}

    def _get(self, todo_id):
        return self._todo(self.db.execute("SELECT id, title, done FROM todos WHERE id = ?",
                                          (todo_id,)).fetchone())

    def all(self):
        with self.lock:
            rows = self.db.execute("SELECT id, title, done FROM todos ORDER BY id").fetchall()
        return [self._todo(r) for r in rows]

    def get(self, todo_id):
        with self.lock:
            return self._get(todo_id)

    def create(self, title):
        with self.lock, self.db:
            return self._get(self.db.execute("INSERT INTO todos (title) VALUES (?)",
                                             (title,)).lastrowid)

    def update(self, todo_id, changes):
        with self.lock, self.db:
            todo = self._get(todo_id) | changes
            self.db.execute("UPDATE todos SET title = ?, done = ? WHERE id = ?",
                            (todo["title"], todo["done"], todo_id))
            return todo

    def delete(self, todo_id):
        with self.lock, self.db:
            self._get(todo_id)
            self.db.execute("DELETE FROM todos WHERE id = ?", (todo_id,))

    def close(self):
        with self.lock:
            self.db.close()


def check_fields(body, required=()):
    unknown = set(body) - {"title", "done"}
    if unknown:
        raise ApiError(400, f"unknown field: {sorted(unknown)[0]}")
    for field in required:
        if field not in body:
            raise ApiError(400, f"{field} is required")
    if "title" in body:
        title = body["title"]
        if not isinstance(title, str) or not title.strip() or len(title) > MAX_TITLE:
            raise ApiError(400, f"title must be 1 to {MAX_TITLE} characters of text")
    if "done" in body and not isinstance(body["done"], bool):
        raise ApiError(400, "done must be true or false")
    return body


class Handler(BaseHTTPRequestHandler):
    timeout = 30  # a client that stalls does not hold its thread forever

    def reply(self, status, body):
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        if status >= 400:
            self.send_header("Connection", "close")  # an unread body must not become a request
        self.end_headers()
        self.wfile.write(data)

    def body(self):
        try:
            length = int(self.headers.get("Content-Length", ""))
        except ValueError:
            raise ApiError(411, "Content-Length is required") from None
        if length < 0:
            raise ApiError(400, "bad Content-Length")
        if length > MAX_BODY:
            raise ApiError(413, f"the body is over {MAX_BODY} bytes")
        try:
            body = json.loads(self.rfile.read(length))
        except (ValueError, RecursionError):
            raise ApiError(400, "the body is not valid JSON") from None
        if not isinstance(body, dict):
            raise ApiError(400, "the body must be a JSON object")
        return body

    def handle_api(self, method):
        store = self.server.store
        try:
            path = self.path.split("?", 1)[0]
            one = re.fullmatch(r"/todos/([0-9]{1,18})", path)
            if path == "/todos" and method in ("GET", "POST"):
                if method == "GET":
                    return self.reply(200, store.all())
                return self.reply(201, store.create(check_fields(self.body(), ["title"])["title"]))
            if one and method in ("GET", "PATCH", "DELETE"):
                todo_id = int(one[1])
                if method == "GET":
                    return self.reply(200, store.get(todo_id))
                if method == "PATCH":
                    return self.reply(200, store.update(todo_id, check_fields(self.body())))
                store.delete(todo_id)
                return self.reply(200, {})
            if one or path == "/todos":
                raise ApiError(405, f"{method} is not allowed here")
            raise ApiError(404, "no such page")
        except ApiError as e:
            return self.reply(e.status, {"error": str(e)})
        except sqlite3.Error as e:
            self.log_error("database: %s", e)
            return self.reply(500, {"error": "internal error"})

    def do_GET(self):
        self.handle_api("GET")

    def do_POST(self):
        self.handle_api("POST")

    def do_PATCH(self):
        self.handle_api("PATCH")

    def do_DELETE(self):
        self.handle_api("DELETE")


class Server(ThreadingHTTPServer):
    def __init__(self, address, store):
        super().__init__(address, Handler)
        self.store = store


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8000)
    parser.add_argument("--db", default="todos.db", help="SQLite file (default: todos.db)")
    args = parser.parse_args()
    server = Server((args.host, args.port), Store(args.db))
    for sig in (signal.SIGTERM, signal.SIGINT):
        signal.signal(sig, lambda *_: threading.Thread(target=server.shutdown).start())
    server.serve_forever()
    server.server_close()
    server.store.close()


if __name__ == "__main__":
    main()
