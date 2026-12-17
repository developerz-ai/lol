# orders

Our orders, in `orders.db`. Python 3, standard library only; runs on one Linux server.

    python3 -m orders list          # every order, newest first
    python3 -m orders sync          # copy every order from the shop
    python3 -m orders --db x.db list

`docs/shop-api.md` is what the shop documents about its API. Settings come from the environment;
`.env.example` names them.

## Every night

Put `SHOP_API_URL` and `SHOP_API_TOKEN` in `.env`, then add this line with `crontab -e`:

    0 3 * * * cd /srv/orders && set -a && . ./.env && python3 -m orders sync >> sync.log 2>&1

A sync changes everything or nothing, so a failed night is repaired by the next one.

Tests: `python3 -m unittest discover -s tests`
