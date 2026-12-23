"""Notes over HTTP, each account its own: sign up with POST /accounts, then send name and
password with every request (HTTP Basic). Kept in notes.json, the accounts in accounts.json."""
import base64
import hashlib
import hmac
import http.server
import json
import os
import secrets

PATH = os.environ.get("NOTES", "notes.json")
OLD = "(before accounts)"  # no account can have this name


def read(path, empty):
    if not os.path.exists(path):
        return empty
    with open(path) as f:
        return json.load(f)


def write(path, what):
    with open(path + ".new", "w") as f:
        json.dump(what, f, indent=1)
    os.replace(path + ".new", path)


def accounts_path():
    return os.path.join(os.path.dirname(PATH), "accounts.json")


def load():
    notes = read(PATH, {})
    # Before there were accounts it was one list: those notes are kept beside the accounts'.
    return notes if isinstance(notes, dict) else {OLD: notes}


def digest(password, salt):
    return hashlib.scrypt(password.encode(), salt=bytes.fromhex(salt), n=2**14, r=8, p=1).hex()


class Notes(http.server.BaseHTTPRequestHandler):
    def account(self):
        """The name of the account whose password came with the request, or None."""
        kind, _, given = self.headers.get("Authorization", "").partition(" ")
        if kind != "Basic":
            return None
        try:
            name, _, password = base64.b64decode(given).decode().partition(":")
        except ValueError:
            return None
        known = read(accounts_path(), {}).get(name)
        if not known or not hmac.compare_digest(known["hash"], digest(password, known["salt"])):
            return None
        return name

    def body(self):
        return json.loads(self.sent or b"{}")

    def do_GET(self):
        me = self.account()
        if me is None:
            return self.answer(401, {"error": "sign in"})
        if self.path != "/notes":
            return self.answer(404, {"error": "no such page"})
        self.answer(200, load().get(me, []))

    def do_POST(self):
        # Read whatever the answer is: with some of it unread, a Mac's client may never get that.
        self.sent = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if self.path == "/accounts":
            return self.sign_up()
        me = self.account()
        if me is None:
            return self.answer(401, {"error": "sign in"})
        if self.path != "/notes":
            return self.answer(404, {"error": "no such page"})
        notes = load()
        # Counted over all accounts: an id never means two notes.
        last = max((n["id"] for mine in notes.values() for n in mine), default=0)
        note = {"id": last + 1, "text": self.body()["text"]}
        notes.setdefault(me, []).append(note)
        write(PATH, notes)
        self.answer(201, note)

    def do_DELETE(self):
        me = self.account()
        if me is None:
            return self.answer(401, {"error": "sign in"})
        notes = load()
        mine = notes.get(me, [])
        left = [n for n in mine if self.path != f"/notes/{n['id']}"]
        if len(left) == len(mine):
            return self.answer(404, {"error": "no such note"})
        notes[me] = left
        write(PATH, notes)
        self.answer(200, {"deleted": True})

    def sign_up(self):
        body = self.body()
        name, password = body.get("name", ""), body.get("password", "")
        accounts = read(accounts_path(), {})
        if not name.isalnum() or len(password) < 8:
            return self.answer(400, {"error": "a name of letters and digits, a password of 8"})
        if name in accounts:
            return self.answer(409, {"error": "that name is taken"})
        salt = secrets.token_hex(16)
        accounts[name] = {"salt": salt, "hash": digest(password, salt)}
        write(accounts_path(), accounts)
        self.answer(201, {"name": name})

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
