import json
import os
from decimal import Decimal, InvalidOperation
from pathlib import Path


def to_cents(euros):
    """Exact: the decimal digits of the number, never its binary value."""
    try:
        cents = Decimal(str(euros)) * 100
        if cents == cents.to_integral_value():
            return int(cents)
    except (InvalidOperation, ValueError, OverflowError):
        pass
    raise ValueError(f"{euros!r} is not an amount in euros and whole cents")


def to_euros(cents):
    return f"{Decimal(cents) / 100:.2f}"


def load(path):
    """Entries as {"what", "cents"}. A file from before cents is a bare list with `price` in
    euros; the number alone can't tell (20 was 20 euros), so the new file says what it is."""
    path = Path(path)
    if not path.exists():
        return []
    data = json.loads(path.read_text())
    if isinstance(data, list):
        # Old sums could carry more digits than a cent; the till always showed two.
        return [{"what": e["what"], "cents": round(Decimal(str(e["price"])) * 100)} for e in data]
    return data["entries"]


def save(path, entries):
    new = Path(f"{path}.new")
    new.write_text(json.dumps({"unit": "cents", "entries": entries}, indent=2) + "\n")
    os.replace(new, path)  # a till switched off halfway keeps the old file


def add(path, what, euros):
    entries = load(path)
    entries.append({"what": what, "cents": to_cents(euros)})
    save(path, entries)


def total(path):
    return sum(entry["cents"] for entry in load(path))
