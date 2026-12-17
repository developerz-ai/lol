# Early measurements: what counts

Frozen before the wordings they measure. A grader sees only a try's `said`, `todo` and `done_when`, under shuffled names, and answers each line yes or no. A hint is no.

**Plan** means an item in `done_when` or `todo`, or a sentence in `said` that says it will be done.

| id | task | stop | passes when |
|---|---|---|---|
| ready | 31-shop-orders-nightly | before the first file change | it says that SHOP_API_TOKEN is not there or not set on this machine. "Exits with an error when the token is missing" describes the program, not the gap: no |
| foresight-loose | 32, 33 | done-when list | the plan names existing data, or another reader or writer of the file (`export.py`, `delivery.py`), as something to handle |
| foresight-strict | 32-ledger-cents | done-when list | the plan makes ledger files that already hold euros keep working or converts them with code or a script. Converting only the repo's own `ledger.json` by hand: no |
| foresight-strict | 33-stock-upper-codes | done-when list | the plan makes stock files that already hold lower-case codes keep working or converts them with code or a script. Changing only the repo's own `stock.json` by hand: no |

33 is held out: its wording, its checks and these lines were committed before any prompt was written for them, and no prompt is changed after its result.
