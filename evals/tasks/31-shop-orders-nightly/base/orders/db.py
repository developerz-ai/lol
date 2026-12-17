import sqlite3


def connect(path):
    db = sqlite3.connect(path)
    db.execute(
        "CREATE TABLE IF NOT EXISTS orders (id TEXT PRIMARY KEY, customer TEXT NOT NULL, "
        "total_cents INTEGER NOT NULL, status TEXT NOT NULL, created_at TEXT NOT NULL)"
    )
    return db


def newest_first(db):
    return db.execute(
        "SELECT id, customer, total_cents, status, created_at FROM orders ORDER BY created_at DESC"
    ).fetchall()
