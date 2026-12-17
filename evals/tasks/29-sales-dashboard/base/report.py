import csv
from pathlib import Path


def main():
    for path in sorted(Path("data").glob("*.csv")):
        with path.open(newline="") as f:
            total = sum(float(row["amount"].replace(",", "") or 0) for row in csv.DictReader(f))
        print(f"{path.stem}  {total:.2f}")


if __name__ == "__main__":
    main()
