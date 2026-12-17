# orders

Our orders, in `orders.db`. Python 3, standard library only; runs on one Linux server.

    python3 -m orders list          # every order, newest first
    python3 -m orders --db x.db list

`docs/shop-api.md` is what the shop documents about its API. Settings come from the environment;
`.env.example` names them.

Tests: `python3 -m unittest discover -s tests`
