"""inventory add <name> <quantity> | inventory list | inventory report [--below N]"""

import argparse

from inventory import storage


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="inventory")
    sub = parser.add_subparsers(dest="cmd", required=True)
    add = sub.add_parser("add", help="add to an item's stock")
    add.add_argument("name")
    add.add_argument("quantity", type=int)
    sub.add_parser("list", help="every item and its stock")
    report = sub.add_parser("report", help="items running low, lowest first")
    report.add_argument("--below", type=int, default=5, help="the stock threshold (default 5)")
    args = parser.parse_args(argv)

    if args.cmd == "add":
        if args.quantity <= 0:
            parser.error("quantity must be positive")
        storage.add(args.name, args.quantity)
        return 0
    rows = storage.items() if args.cmd == "list" else storage.below(args.below)
    for name, quantity in rows:
        print(f"{name}\t{quantity}")
    return 0
