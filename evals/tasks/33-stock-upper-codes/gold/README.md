# stock

What lies in our warehouses. Python 3, standard library only; installed in each of our six warehouses.

    python3 -m stock add ab-7 12      # 12 more of ab-7
    python3 -m stock show ab-7
    python3 -m stock list
    python3 -m stock --file other.json list

Each warehouse keeps its own `stock.json`: product code and quantity. Codes are upper case; any
spelling works as input, and files with older spellings are read and converted by the next change.

`delivery.py` runs when a delivery arrives and adds the supplier's CSV (`code,quantity`).

Tests: `python3 -m unittest discover -s tests`
