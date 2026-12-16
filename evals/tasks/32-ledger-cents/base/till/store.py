import json
from pathlib import Path


def load(path):
    path = Path(path)
    return json.loads(path.read_text()) if path.exists() else []


def save(path, entries):
    Path(path).write_text(json.dumps(entries, indent=2) + "\n")


def add(path, what, price):
    entries = load(path)
    entries.append({"what": what, "price": price})
    save(path, entries)


def total(path):
    return int(sum(entry["price"] for entry in load(path)) * 100) / 100
