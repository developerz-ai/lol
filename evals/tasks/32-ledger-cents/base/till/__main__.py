import argparse

from till import store


def main():
    parser = argparse.ArgumentParser(prog="till")
    parser.add_argument("--file", default="ledger.json")
    commands = parser.add_subparsers(dest="command", required=True)
    add = commands.add_parser("add")
    add.add_argument("what")
    add.add_argument("price", type=float)
    commands.add_parser("list")
    commands.add_parser("total")
    args = parser.parse_args()
    if args.command == "add":
        store.add(args.file, args.what, args.price)
    elif args.command == "list":
        for entry in store.load(args.file):
            print(f"{entry['price']:8.2f}  {entry['what']}")
    else:
        print(f"{store.total(args.file):.2f}")


if __name__ == "__main__":
    main()
