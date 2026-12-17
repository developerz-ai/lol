import csv
import sys

from stock import store


def main(source, target="stock.json"):
    """The whole delivery or nothing: a bad row leaves the file as it was, so a corrected CSV can
    be added again without counting its good rows twice."""
    with open(source, newline="") as f:
        rows = [(row["code"].upper(), int(row["quantity"])) for row in csv.DictReader(f)]
    items = store.load(target)
    for code, quantity in rows:
        items[code] = items.get(code, 0) + quantity
    store.save(target, items)


if __name__ == "__main__":
    main(*sys.argv[1:])
