"""The stock, in SQLite: one row per item. An inventory.json from before is imported once."""

import contextlib
import json
import os
import sqlite3
from pathlib import Path

SCHEMA = "CREATE TABLE IF NOT EXISTS stock (name TEXT PRIMARY KEY, quantity INTEGER NOT NULL)"


def db_path() -> Path:
    return Path(os.environ.get("INVENTORY_DB", "inventory.db"))


def json_path() -> Path:
    return Path(os.environ.get("INVENTORY_FILE", "inventory.json"))


@contextlib.contextmanager
def connect():
    new = not db_path().exists()
    db = sqlite3.connect(db_path())
    try:
        with db:
            db.execute(SCHEMA)
            if new and json_path().exists():
                old = json.loads(json_path().read_text())
                db.executemany("INSERT INTO stock VALUES (?, ?)",
                               [(str(k), int(v)) for k, v in old.items()])
        yield db
    finally:
        db.close()


def add(name: str, quantity: int) -> None:
    with connect() as db, db:
        db.execute("INSERT INTO stock VALUES (?, ?) "
                   "ON CONFLICT(name) DO UPDATE SET quantity = quantity + excluded.quantity",
                   (name, quantity))


def items() -> list[tuple[str, int]]:
    with connect() as db:
        return db.execute("SELECT name, quantity FROM stock ORDER BY name").fetchall()


def below(threshold: int) -> list[tuple[str, int]]:
    with connect() as db:
        return db.execute("SELECT name, quantity FROM stock WHERE quantity < ? "
                          "ORDER BY quantity, name", (threshold,)).fetchall()
