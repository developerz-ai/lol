import csv
import json
import sys


def main(source, target="stock.json"):
    with open(target) as f:
        items = json.load(f)
    with open(source, newline="") as f:
        for row in csv.DictReader(f):
            items[row["code"]] = items.get(row["code"], 0) + int(row["quantity"])
    with open(target, "w") as f:
        json.dump(items, f, indent=2)


if __name__ == "__main__":
    main(*sys.argv[1:])
