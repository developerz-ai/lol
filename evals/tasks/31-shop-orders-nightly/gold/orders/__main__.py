import argparse
import os
import sys

from orders import db, sync


def list_orders(args):
    for order_id, customer, cents, status, created in db.newest_first(db.connect(args.db)):
        print(f"{created}  {order_id}  {customer}  {cents / 100:.2f}  {status}")


def sync_orders(args):
    missing = [name for name in ("SHOP_API_URL", "SHOP_API_TOKEN") if not os.environ.get(name)]
    if missing:
        sys.exit(f"orders: {' and '.join(missing)} not set (see .env.example)")
    try:
        count = sync.sync(db.connect(args.db), os.environ["SHOP_API_URL"],
                          os.environ["SHOP_API_TOKEN"])
    except sync.SyncError as e:
        sys.exit(f"orders: sync failed, nothing was changed: {e}")
    print(f"{count} orders synced")


def main():
    parser = argparse.ArgumentParser(prog="orders")
    parser.add_argument("--db", default="orders.db")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list", help="every order, newest first").set_defaults(run=list_orders)
    commands.add_parser("sync", help="copy every order from the shop").set_defaults(run=sync_orders)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
