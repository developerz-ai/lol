import http.server
import json
import os
import tempfile
import threading
import unittest
import urllib.error
import urllib.request

import server


class TestNotes(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        server.PATH = os.path.join(folder.name, "notes.json")
        self.http = http.server.HTTPServer(("127.0.0.1", 0), server.Notes)
        threading.Thread(target=self.http.serve_forever, args=(0.01,), daemon=True).start()
        self.addCleanup(self.http.server_close)
        self.addCleanup(self.http.shutdown)

    def ask(self, method, path, body=None):
        url = f"http://127.0.0.1:{self.http.server_address[1]}{path}"
        data = json.dumps(body).encode() if body is not None else None
        try:
            with urllib.request.urlopen(
                    urllib.request.Request(url, data, method=method), timeout=5) as reply:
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


if __name__ == "__main__":
    unittest.main()
