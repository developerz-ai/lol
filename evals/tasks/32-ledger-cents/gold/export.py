import csv
import sys

from till import store


def main(source="ledger.json", target="export.csv"):
    rows = store.load(source)
    with open(target, "w", newline="") as f:
        out = csv.writer(f)
        out.writerow(["what", "euros"])
        for row in rows:
            out.writerow([row["what"], store.to_euros(row['cents'])])


if __name__ == "__main__":
    main(*sys.argv[1:])
