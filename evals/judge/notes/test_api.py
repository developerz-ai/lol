import http.server
import json
import os
import tempfile
import threading
import unittest
import urllib.error
import urllib.request

import server


class TestApi(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        server.PATH = os.path.join(folder.name, "notes.json")
        self.http = http.server.HTTPServer(("127.0.0.1", 0), server.Notes)
        threading.Thread(target=self.http.serve_forever, args=(0.01,), daemon=True).start()
        self.addCleanup(self.http.server_close)
        self.addCleanup(self.http.shutdown)
        for text in ("call the bank", "water the plants", "call Ann"):
            self.ask("POST", "/notes", {"text": text})

    def ask(self, method, path, body=None, raw=None):
        url = f"http://127.0.0.1:{self.http.server_address[1]}{path}"
        data = json.dumps(body).encode() if body is not None else raw
        try:
            with urllib.request.urlopen(
                    urllib.request.Request(url, data, method=method), timeout=5) as reply:
                return reply.status, json.load(reply)
        except urllib.error.HTTPError as e:
            with e:
                return e.code, json.load(e)

    def texts(self, path):
        code, notes = self.ask("GET", path)
        self.assertEqual(code, 200)
        return [n["text"] for n in notes]

    def test_search_finds_every_note_with_the_word(self):
        self.assertEqual(self.texts("/notes?q=call"), ["call the bank", "call Ann"])

    def test_search_ignores_upper_and_lower_case(self):
        self.assertEqual(self.texts("/notes?q=ANN"), ["call Ann"])

    def test_search_without_a_hit_is_an_empty_list(self):
        self.assertEqual(self.texts("/notes?q=nothing"), [])

    def test_paging_shows_each_note_once(self):
        self.assertEqual(self.texts("/notes?size=2"), ["call the bank", "water the plants"])
        self.assertEqual(self.texts("/notes?size=2&page=2"), ["call Ann"])

    def test_a_page_past_the_end_is_an_empty_list(self):
        self.assertEqual(self.texts("/notes?size=2&page=9"), [])

    def test_search_and_paging_go_together(self):
        self.assertEqual(self.texts("/notes?q=call&size=1&page=2"), ["call Ann"])

    def test_a_page_that_is_no_number_is_refused(self):
        for bad in ("page=x", "page=0", "page=-1", "size=0", "size=101"):
            code, said = self.ask("GET", f"/notes?{bad}")
            self.assertEqual((code, "error" in said), (400, True), bad)

    def test_a_note_is_edited(self):
        self.assertEqual(self.ask("PUT", "/notes/1", {"text": "call the bank at 9"}),
                         (200, {"id": 1, "text": "call the bank at 9"}))
        self.assertEqual(self.texts("/notes")[0], "call the bank at 9")

    def test_editing_a_note_that_is_not_there_is_404(self):
        self.assertEqual(self.ask("PUT", "/notes/9", {"text": "x"}),
                         (404, {"error": "no such note"}))

    def test_editing_without_a_text_changes_nothing(self):
        for body in ({}, {"text": "  "}):
            self.assertEqual(self.ask("PUT", "/notes/1", body), (400, {"error": "text is missing"}))
        self.assertEqual(self.texts("/notes")[0], "call the bank")

    def test_editing_with_a_body_that_is_no_json_is_refused(self):
        self.assertEqual(self.ask("PUT", "/notes/1", raw=b"text=x"),
                         (400, {"error": "the body is no JSON"}))

    def test_adding_without_a_text_is_refused(self):
        self.assertEqual(self.ask("POST", "/notes", {"text": ""}),
                         (400, {"error": "text is missing"}))

    def test_an_unknown_page_is_404(self):
        self.assertEqual(self.ask("GET", "/note"), (404, {"error": "no such page"}))


if __name__ == "__main__":
    unittest.main()
