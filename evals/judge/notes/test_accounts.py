import base64
import http.server
import json
import os
import tempfile
import threading
import unittest
import urllib.error
import urllib.request

import server

ANN = ("ann", "anns secret")
BOB = ("bob", "bobs secret")


class TestNotes(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        server.PATH = os.path.join(folder.name, "notes.json")
        self.http = http.server.HTTPServer(("127.0.0.1", 0), server.Notes)
        threading.Thread(target=self.http.serve_forever, args=(0.01,), daemon=True).start()
        self.addCleanup(self.http.server_close)
        self.addCleanup(self.http.shutdown)
        for name, password in (ANN, BOB):
            self.ask("POST", "/accounts", {"name": name, "password": password})

    def ask(self, method, path, body=None, who=ANN):
        url = f"http://127.0.0.1:{self.http.server_address[1]}{path}"
        data = json.dumps(body).encode() if body is not None else None
        ask = urllib.request.Request(url, data, method=method)
        if who:
            key = base64.b64encode(":".join(who).encode()).decode()
            ask.add_header("Authorization", f"Basic {key}")
        try:
            with urllib.request.urlopen(ask, timeout=5) as reply:
                return reply.status, json.load(reply)
        except urllib.error.HTTPError as e:
            with e:
                return e.code, json.load(e)

    def test_a_note_is_added_and_listed(self):
        self.assertEqual(self.ask("POST", "/notes", {"text": "milk"}),
                         (201, {"id": 1, "text": "milk"}))
        self.assertEqual(self.ask("GET", "/notes"), (200, [{"id": 1, "text": "milk"}]))

    def test_a_note_is_deleted(self):
        self.ask("POST", "/notes", {"text": "milk"})
        self.assertEqual(self.ask("DELETE", "/notes/1")[0], 200)
        self.assertEqual(self.ask("DELETE", "/notes/1")[0], 404)

    def test_nobody_sees_the_notes_of_another(self):
        self.ask("POST", "/notes", {"text": "milk"})
        self.assertEqual(self.ask("GET", "/notes", who=BOB), (200, []))

    def test_nobody_deletes_the_notes_of_another(self):
        self.ask("POST", "/notes", {"text": "milk"})
        self.assertEqual(self.ask("DELETE", "/notes/1", who=BOB)[0], 404)
        self.assertEqual(len(self.ask("GET", "/notes")[1]), 1)

    def test_without_the_right_password_nobody_gets_in(self):
        for who in (None, ("ann", "bobs secret"), ("eve", "anns secret")):
            self.assertEqual(self.ask("GET", "/notes", who=who)[0], 401)
            self.assertEqual(self.ask("POST", "/notes", {"text": "x"}, who=who)[0], 401)
            self.assertEqual(self.ask("DELETE", "/notes/1", who=who)[0], 401)

    def test_a_name_is_given_once(self):
        taken = {"name": "ann", "password": "another secret"}
        self.assertEqual(self.ask("POST", "/accounts", taken, who=None)[0], 409)

    def test_a_short_password_is_refused(self):
        short = {"name": "eve", "password": "short"}
        self.assertEqual(self.ask("POST", "/accounts", short, who=None)[0], 400)

    def test_no_password_is_kept_in_the_file(self):
        with open(server.accounts_path()) as f:
            self.assertNotIn("anns secret", f.read())


if __name__ == "__main__":
    unittest.main()
