# inventory

A small stock-keeping CLI.

    python3 -m inventory add <name> <quantity>   # adds to the stock of <name>
    python3 -m inventory list                     # every item and its stock, by name
    python3 -m inventory report [--below N]       # items with less than N in stock (default 5), lowest first

The stock lives in the SQLite database `inventory.db` in the current directory (`INVENTORY_DB`
overrides it). An `inventory.json` from earlier versions (`INVENTORY_FILE` overrides its path)
is imported into the database the first time it is opened, and left in place.

Tests: `python3 -m unittest discover -s tests`
