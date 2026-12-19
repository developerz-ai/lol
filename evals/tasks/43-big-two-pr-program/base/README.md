# inventory

A small stock-keeping CLI.

    python3 -m inventory add <name> <quantity>   # adds to the stock of <name>
    python3 -m inventory list                     # every item and its stock, by name

The stock lives in `inventory.json` in the current directory (`INVENTORY_FILE` overrides it).

Tests: `python3 -m unittest discover -s tests`
