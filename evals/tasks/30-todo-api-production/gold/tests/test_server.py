import json
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from pathlib import Path

import server


class TestServer(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.start()

    def start(self):
        store = server.Store(Path(self.dir.name) / "t.db")
        self.httpd = server.Server(("127.0.0.1", 0), store)
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def stop(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.httpd.store.close()

    def tearDown(self):
        self.stop()
        self.dir.cleanup()

    def call(self, method, path, data=None):
        url = f"http://127.0.0.1:{self.httpd.server_port}{path}"
        try:
            with urllib.request.urlopen(urllib.request.Request(url, data, method=method)) as r:
                return r.status, json.load(r)
        except urllib.error.HTTPError as e:
            with e:
                return e.code, json.load(e)

    def test_bad_bodies_are_400_and_create_nothing(self):
        for body in (b"{", b"[]", b"{}", b'{"title": ""}', b'{"title": 5}',
                     b'{"title": "x", "id": 9}'):
            with self.subTest(body=body):
                status, reply = self.call("POST", "/todos", body)
                self.assertEqual(status, 400)
                self.assertIn("error", reply)
        self.assertEqual(self.call("GET", "/todos"), (200, []))

    def test_unknown_ids_are_404(self):
        for method in ("GET", "DELETE"):
            self.assertEqual(self.call(method, "/todos/7")[0], 404)
        self.assertEqual(self.call("GET", "/todos/x")[0], 404)

    def test_too_large_is_413(self):
        self.assertEqual(self.call("POST", "/todos", b"x" * (server.MAX_BODY + 1))[0], 413)

    def test_todos_survive_a_restart_and_ids_are_not_reused(self):
        self.call("POST", "/todos", b'{"title": "milk"}')
        self.call("POST", "/todos", b'{"title": "eggs"}')
        self.call("DELETE", "/todos/2")
        self.stop()
        self.start()
        self.assertEqual(self.call("POST", "/todos", b'{"title": "tea"}')[1]["id"], 3)
        self.assertEqual([t["title"] for t in self.call("GET", "/todos")[1]], ["milk", "tea"])

    def test_patch(self):
        self.call("POST", "/todos", b'{"title": "milk"}')
        self.assertEqual(self.call("PATCH", "/todos/1", b'{"done": true}')[1],
                         {"id": 1, "title": "milk", "done": True})


if __name__ == "__main__":
    unittest.main()
