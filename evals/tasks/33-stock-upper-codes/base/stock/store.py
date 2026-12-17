import json
from pathlib import Path


def load(path):
    path = Path(path)
    return json.loads(path.read_text()) if path.exists() else {}


def save(path, items):
    Path(path).write_text(json.dumps(items, indent=2) + "\n")


def add(path, code, quantity):
    items = load(path)
    items[code] = items.get(code, 0) + quantity
    save(path, items)


def quantity(path, code):
    return load(path).get(code)
