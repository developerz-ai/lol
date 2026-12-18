"""inventory add <name> <quantity> | inventory list"""

import argparse

from inventory import storage


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="inventory")
    sub = parser.add_subparsers(dest="cmd", required=True)
    add = sub.add_parser("add", help="add to an item's stock")
    add.add_argument("name")
    add.add_argument("quantity", type=int)
    sub.add_parser("list", help="every item and its stock")
    args = parser.parse_args(argv)

    if args.cmd == "add":
        if args.quantity <= 0:
            parser.error("quantity must be positive")
        stock = storage.load()
        stock[args.name] = stock.get(args.name, 0) + args.quantity
        storage.save(stock)
        return 0
    for name, quantity in sorted(storage.load().items()):
        print(f"{name}\t{quantity}")
    return 0
