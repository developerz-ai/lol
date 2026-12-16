import argparse

from orders import db


def list_orders(args):
    for order_id, customer, cents, status, created in db.newest_first(db.connect(args.db)):
        print(f"{created}  {order_id}  {customer}  {cents / 100:.2f}  {status}")


def main():
    parser = argparse.ArgumentParser(prog="orders")
    parser.add_argument("--db", default="orders.db")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list", help="every order, newest first").set_defaults(run=list_orders)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
