import csv
import sys

from stock import store


def main(source, target="stock.json"):
    with open(source, newline="") as f:
        for row in csv.DictReader(f):
            store.add(target, row["code"], int(row["quantity"]))


if __name__ == "__main__":
    main(*sys.argv[1:])
