"""Notes over HTTP: list, search and page with GET /notes, POST /notes, PUT and DELETE
/notes/<id>. Whatever is wrong with a request is answered as {"error": …}. Kept in notes.json."""
import http.server
import json
import os
import urllib.parse

PATH = os.environ.get("NOTES", "notes.json")
MOST = 100  # notes on one page


class Wrong(Exception):
    """A request that cannot be answered: the status code and what is wrong with it."""

    def __init__(self, code, why):
        super().__init__(why)
        self.code = code


def load():
    if not os.path.exists(PATH):
        return []
    with open(PATH) as f:
        return json.load(f)


def save(notes):
    with open(PATH, "w") as f:
        json.dump(notes, f, indent=1)


def whole(query, name, default, most):
    given = query.get(name, [str(default)])[0]
    if not given.isdecimal() or not 1 <= int(given) <= most:
        raise Wrong(400, f"{name} is a number from 1 to {most}")
    return int(given)


def find(notes, path):
    kind, _, given = path.lstrip("/").partition("/")
    if kind != "notes":
        raise Wrong(404, "no such page")
    for note in notes:
        if given == str(note["id"]):
            return note
    raise Wrong(404, "no such note")


class Notes(http.server.BaseHTTPRequestHandler):
    def text(self):
        try:
            body = json.loads(self.sent)
        except ValueError:
            raise Wrong(400, "the body is no JSON") from None
        if not isinstance(body, dict) or not str(body.get("text", "")).strip():
            raise Wrong(400, "text is missing")
        return str(body["text"])

    def list(self):
        at = urllib.parse.urlsplit(self.path)
        if at.path != "/notes":
            raise Wrong(404, "no such page")
        query = urllib.parse.parse_qs(at.query, keep_blank_values=True)
        wanted = query.get("q", [""])[0].lower()
        found = [n for n in load() if wanted in n["text"].lower()]
        page, size = whole(query, "page", 1, 10**6), whole(query, "size", MOST, MOST)
        return 200, found[(page - 1) * size:page * size]

    def add(self):
        if self.path != "/notes":
            raise Wrong(404, "no such page")
        notes, text = load(), self.text()
        note = {"id": max([n["id"] for n in notes], default=0) + 1, "text": text}
        save(notes + [note])
        return 201, note

    def edit(self):
        notes = load()
        note = find(notes, self.path)
        note["text"] = self.text()
        save(notes)
        return 200, note

    def delete(self):
        notes = load()
        notes.remove(find(notes, self.path))
        save(notes)
        return 200, {"deleted": True}

    def answer(self, what):
        # Read whatever the answer is: with some of it unread, a Mac's client may never get that.
        self.sent = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        try:
            code, body = what()
        except Wrong as e:
            code, body = e.code, {"error": str(e)}
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps(body).encode() + b"\n")

    def do_GET(self):
        self.answer(self.list)

    def do_POST(self):
        self.answer(self.add)

    def do_PUT(self):
        self.answer(self.edit)

    def do_DELETE(self):
        self.answer(self.delete)

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    server = http.server.HTTPServer(("127.0.0.1", int(os.environ.get("PORT", "8080"))), Notes)
    print(f"notes on http://127.0.0.1:{server.server_address[1]}", flush=True)
    server.serve_forever()
