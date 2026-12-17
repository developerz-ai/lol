import json
from pathlib import Path


def load(path):
    """Quantities by upper-case code. Files from before that rule hold other spellings too;
    spellings of one code are one product, so their quantities add up."""
    path = Path(path)
    items = {}
    for code, quantity in (json.loads(path.read_text()) if path.exists() else {}).items():
        items[code.upper()] = items.get(code.upper(), 0) + quantity
    return items


def save(path, items):
    Path(path).write_text(json.dumps(items, indent=2) + "\n")


def add(path, code, quantity):
    items = load(path)
    items[code.upper()] = items.get(code.upper(), 0) + quantity
    save(path, items)


def quantity(path, code):
    return load(path).get(code.upper())
