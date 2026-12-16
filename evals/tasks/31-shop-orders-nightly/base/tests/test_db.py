import unittest

from orders import db


class TestDb(unittest.TestCase):
    def test_newest_first(self):
        conn = db.connect(":memory:")
        conn.execute("INSERT INTO orders VALUES ('1', 'Ada', 100, 'paid', '2026-05-01T00:00:00Z')")
        conn.execute("INSERT INTO orders VALUES ('2', 'Bo', 200, 'paid', '2026-05-02T00:00:00Z')")
        self.assertEqual([row[0] for row in db.newest_first(conn)], ["2", "1"])
        conn.close()


if __name__ == "__main__":
    unittest.main()
