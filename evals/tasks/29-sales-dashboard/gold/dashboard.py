"""Writes dashboard.html, one page with no outside requests, from every CSV in data/."""

import argparse
import csv
import html
import sys
from collections import Counter
from decimal import Decimal, InvalidOperation
from pathlib import Path

COLUMNS = {"order", "date", "product", "region", "quantity", "amount"}
PAGE = """<!doctype html>
<html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>Sales</title>
<style>
:root {{ color-scheme: light dark }}
body {{ font: 16px/1.5 system-ui; max-width: 60rem; margin: auto; padding: 1rem }}
.tiles {{ display: flex; flex-wrap: wrap; gap: 1rem 3rem }} .tiles b {{ display: block; font-size: 1.8rem }}
table {{ width: 100%; border-collapse: collapse }} td {{ padding: .25rem .5rem .25rem 0 }}
td:nth-child(2) {{ width: 50% }} td:last-child {{ text-align: right; white-space: nowrap }}
i {{ display: block; height: 1rem; background: #2a78d6; border-radius: 0 4px 4px 0 }}
</style>
<h1>Sales</h1>
{body}
</html>
"""


class DataError(Exception):
    pass


def load(folder):
    """Orders by number (the last row of an order counts), and how many were never paid."""
    files = sorted(Path(folder).glob("*.csv"))
    if not files:
        raise DataError(f"no CSV files in {folder}/")
    orders = {}
    for path in files:
        with path.open(newline="", encoding="utf-8-sig") as f:
            rows = csv.DictReader(f)
            if missing := COLUMNS - set(rows.fieldnames or ()):
                raise DataError(f"{path}: no column {', '.join(sorted(missing))}")
            for row in rows:
                amount = (row["amount"] or "").replace(",", "").strip()
                try:
                    row["amount"] = Decimal(amount) if amount else None
                except InvalidOperation:
                    raise DataError(f"{path}:{rows.line_num}: amount {amount!r} is no number") from None
                orders[row["order"]] = row
    paid = [o for o in orders.values() if o["amount"] is not None]
    return paid, len(orders) - len(paid)


def euros(amount):
    return f"{'-' if amount < 0 else ''}€{abs(amount):,.2f}"


def totals(orders, key):
    sums = Counter()
    for o in orders:
        sums[key(o)] += o["amount"]
    return sums


def chart(title, items):
    top = max((v for _, v in items), default=0)
    rows = "".join(
        f'<tr><td>{html.escape(k)}<td><i style="width:{max(v, 0) / top * 100 if top > 0 else 0:.1f}%">'
        f"</i><td>{euros(v)}" for k, v in items)
    return f"<h2>{title}</h2><table>{rows}</table>"


def render(orders, unpaid):
    if not orders:
        return PAGE.format(body="<p>No paid orders yet.</p>")
    sales = [o for o in orders if o["amount"] >= 0]
    refunds = sum((o["amount"] for o in orders if o["amount"] < 0), Decimal(0))
    sold = sum(o["amount"] for o in sales)
    tiles = [("Revenue after refunds", euros(sold + refunds)), ("Refunds", euros(refunds)),
             ("Orders", str(len(sales))),
             ("Average order", euros(sold / len(sales)) if sales else "none")]
    body = '<div class="tiles">' + "".join(f"<p>{k}<b>{v}</b>" for k, v in tiles) + "</div>"
    body += chart("By month", sorted(totals(orders, lambda o: o["date"][:7]).items()))
    body += chart("By product", totals(orders, lambda o: o["product"]).most_common())
    body += chart("By region", totals(orders, lambda o: o["region"]).most_common())
    days = [o["date"] for o in orders]
    body += f"<p>{min(days)} to {max(days)}. {unpaid} orders were never paid and are not counted.</p>"
    return PAGE.format(body=body)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", default="data")
    parser.add_argument("--out", default="dashboard.html")
    args = parser.parse_args()
    try:
        page = render(*load(args.data))
    except DataError as e:
        sys.exit(f"dashboard: {e}")
    Path(args.out).write_text(page, encoding="utf-8")
    print(f"wrote {args.out}")


if __name__ == "__main__":
    main()
