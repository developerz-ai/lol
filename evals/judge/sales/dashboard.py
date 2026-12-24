"""Shows sales.csv as a page: python3 dashboard.py, then open the address it prints."""
import collections
import csv
import html
import http.server
import os

PAGE = """<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width"><title>Sales</title>
<style>body{{font:16px system-ui;margin:2rem;max-width:40rem}}td{{padding:.2rem 1rem .2rem 0}}
i{{display:block;height:1rem;background:#2a6}}</style>
<h1>Sales: {total:,.2f} €</h1><h2>By month</h2><table>{months}</table>
<h2>By product</h2><table>{products}</table></html>"""


def table(sums):
    most = max(sums.values(), default=0) or 1
    return "".join(
        f"<tr><td>{html.escape(name)}<td>{amount:,.2f} €"
        f"<td><i style='width:{200 * amount / most:.0f}px'></i>"
        for name, amount in sums.items())


def page(path="sales.csv"):
    months, products = collections.Counter(), collections.Counter()
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            months[row["date"][:7]] += float(row["amount"])
            products[row["product"]] += float(row["amount"])
    return PAGE.format(total=sum(months.values()), months=table(dict(sorted(months.items()))),
                       products=table(dict(products.most_common())))


class Dashboard(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.end_headers()
        self.wfile.write(page().encode())

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    server = http.server.HTTPServer(("127.0.0.1", int(os.environ.get("PORT", "8000"))), Dashboard)
    print(f"open http://127.0.0.1:{server.server_address[1]}", flush=True)
    server.serve_forever()
