import io
import json
import unittest
import urllib.error
from unittest import mock

from orders import db, sync


def order(n, status="paid"):
    return {"id": f"A-{n}", "customer": "Ada", "total_cents": n, "status": status,
            "created_at": f"2026-05-0{n}T00:00:00Z"}


def error(code, headers=None):
    return urllib.error.HTTPError("u", code, "", headers or {}, None)


class TestSync(unittest.TestCase):
    def setUp(self):
        self.conn = db.connect(":memory:")
        self.waits = []

    def tearDown(self):
        self.conn.close()

    def run_sync(self, *replies):
        steps = [r if isinstance(r, Exception) else io.BytesIO(json.dumps(r).encode())
                 for r in replies]
        with mock.patch("urllib.request.urlopen", side_effect=steps):
            return sync.sync(self.conn, "http://shop", "t", self.waits.append)

    def ids(self):
        return [row[0] for row in db.newest_first(self.conn)]

    def test_a_failed_sync_changes_nothing(self):
        with self.assertRaisesRegex(sync.SyncError, "401"):
            self.run_sync({"orders": [order(1)], "next_page": 2}, error(401))
        self.assertEqual(self.ids(), [])

    def test_429_waits_as_told_and_502_is_retried(self):
        self.run_sync(error(429, {"Retry-After": "7"}), error(502),
                      {"orders": [order(1)], "next_page": None})
        self.assertEqual(self.waits, [7, 2])
        self.assertEqual(self.ids(), ["A-1"])

    def test_gives_up_after_five(self):
        with self.assertRaisesRegex(sync.SyncError, "502"):
            self.run_sync(*[error(502)] * sync.TRIES)

    def test_every_page_and_a_changed_order(self):
        self.run_sync({"orders": [order(1)], "next_page": 2}, {"orders": [order(2)], "next_page": None})
        self.run_sync({"orders": [order(1, "refunded"), order(2)], "next_page": None})
        self.assertEqual([(r[0], r[3]) for r in db.newest_first(self.conn)],
                         [("A-2", "paid"), ("A-1", "refunded")])


if __name__ == "__main__":
    unittest.main()
