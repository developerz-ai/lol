"""Notes over HTTP: GET /notes, POST /notes, DELETE /notes/<id>. They are kept in notes.json."""
import http.server
import json
import os

PATH = os.environ.get("NOTES", "notes.json")


def load():
    if not os.path.exists(PATH):
        return []
    with open(PATH) as f:
        return json.load(f)


def save(notes):
    with open(PATH, "w") as f:
        json.dump(notes, f, indent=1)


class Notes(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/notes":
            return self.answer(404, {"error": "no such page"})
        self.answer(200, load())

    def do_POST(self):
        if self.path != "/notes":
            return self.answer(404, {"error": "no such page"})
        notes = load()
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        note = {"id": max([n["id"] for n in notes], default=0) + 1, "text": body["text"]}
        save(notes + [note])
        self.answer(201, note)

    def do_DELETE(self):
        notes = load()
        left = [n for n in notes if self.path != f"/notes/{n['id']}"]
        if len(left) == len(notes):
            return self.answer(404, {"error": "no such note"})
        save(left)
        self.answer(200, {"deleted": True})

    def answer(self, code, what):
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps(what).encode() + b"\n")

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    server = http.server.HTTPServer(("127.0.0.1", int(os.environ.get("PORT", "8080"))), Notes)
    print(f"notes on http://127.0.0.1:{server.server_address[1]}", flush=True)
    server.serve_forever()
