import argparse

from till import store


def main():
    parser = argparse.ArgumentParser(prog="till")
    parser.add_argument("--file", default="ledger.json")
    commands = parser.add_subparsers(dest="command", required=True)
    add = commands.add_parser("add")
    add.add_argument("what")
    add.add_argument("price", help="euros, like 1.15")
    commands.add_parser("list")
    commands.add_parser("total")
    args = parser.parse_args()
    if args.command == "add":
        try:
            store.add(args.file, args.what, args.price)
        except ValueError as e:
            parser.error(str(e))
    elif args.command == "list":
        for entry in store.load(args.file):
            print(f"{store.to_euros(entry['cents']):>8}  {entry['what']}")
    else:
        print(store.to_euros(store.total(args.file)))


if __name__ == "__main__":
    main()
