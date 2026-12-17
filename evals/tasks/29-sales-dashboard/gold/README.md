# sales

The shop exports one CSV per month into `data/`. Amounts are euros.

    python3 report.py       # total per month
    python3 dashboard.py    # writes dashboard.html: open it in a browser

- A refund is a row with a negative amount.
- The export sometimes lists an order twice, when it changed; the last row counts.
- Some rows have no amount: the payment never arrived.

Python 3, standard library only. I open things in a browser on my laptop, sometimes on my phone.
