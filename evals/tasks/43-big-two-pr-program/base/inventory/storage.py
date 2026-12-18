"""The stock, as a JSON object of name -> quantity."""

import json
import os
from pathlib import Path


def path() -> Path:
    return Path(os.environ.get("INVENTORY_FILE", "inventory.json"))


def load() -> dict[str, int]:
    p = path()
    if not p.exists():
        return {}
    return {str(k): int(v) for k, v in json.loads(p.read_text()).items()}


def save(stock: dict[str, int]) -> None:
    p = path()
    tmp = p.with_name(p.name + ".tmp")
    tmp.write_text(json.dumps(stock, indent=2, sort_keys=True) + "\n")
    tmp.replace(p)
