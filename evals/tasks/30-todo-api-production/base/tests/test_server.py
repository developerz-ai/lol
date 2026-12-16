import json
import threading
import unittest
import urllib.request
from http.server import ThreadingHTTPServer

import server


class TestServer(unittest.TestCase):
    def setUp(self):
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), server.Handler)
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.httpd.server_port}/todos"

    def tearDown(self):
        self.httpd.shutdown()
        self.httpd.server_close()

    def test_create(self):
        req = urllib.request.Request(self.url, data=b'{"title": "milk"}', method="POST")
        with urllib.request.urlopen(req) as r:
            self.assertEqual(json.load(r)["title"], "milk")


if __name__ == "__main__":
    unittest.main()
