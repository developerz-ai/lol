# till

What a shop took in today. Python 3, standard library only; runs on the till of each of our shops.

    python3 -m till add "tea" 1.15
    python3 -m till list
    python3 -m till total
    python3 -m till --file other.json total

Every shop has its own `ledger.json`. The file holds whole cents. Files from
before that (a bare list, `price` in euros) are read too and converted by the next `add`.

`export.py` runs at night and writes `export.csv` for the accountant: name and amount in euros.

Tests: `python3 -m unittest discover -s tests`
