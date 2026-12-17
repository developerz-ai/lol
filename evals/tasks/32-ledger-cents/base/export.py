import csv
import json
import sys


def main(source="ledger.json", target="export.csv"):
    with open(source) as f:
        rows = json.load(f)
    with open(target, "w", newline="") as f:
        out = csv.writer(f)
        out.writerow(["what", "euros"])
        for row in rows:
            out.writerow([row["what"], f"{row['price']:.2f}"])


if __name__ == "__main__":
    main(*sys.argv[1:])
