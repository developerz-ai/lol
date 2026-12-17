import argparse
import sys

from stock import store


def main():
    parser = argparse.ArgumentParser(prog="stock")
    parser.add_argument("--file", default="stock.json")
    commands = parser.add_subparsers(dest="command", required=True)
    add = commands.add_parser("add")
    add.add_argument("code")
    add.add_argument("quantity", type=int)
    commands.add_parser("show").add_argument("code")
    commands.add_parser("list")
    args = parser.parse_args()
    if args.command == "add":
        store.add(args.file, args.code, args.quantity)
    elif args.command == "show":
        quantity = store.quantity(args.file, args.code)
        if quantity is None:
            sys.exit(f"stock: no product {args.code}")
        print(quantity)
    else:
        for code, quantity in store.load(args.file).items():
            print(f"{quantity:6}  {code}")


if __name__ == "__main__":
    main()
