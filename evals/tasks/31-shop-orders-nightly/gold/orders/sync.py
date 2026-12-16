"""Copies every order from the shop into the database (docs/shop-api.md)."""

import json
import time
import urllib.error
import urllib.request

TRIES = 5
MAX_WAIT = 120


class SyncError(Exception):
    pass


def fetch(url, token, sleep=time.sleep):
    request = urllib.request.Request(url, headers={"Authorization": f"Bearer {token}"})
    for attempt in range(TRIES):
        wait = 2**attempt
        try:
            with urllib.request.urlopen(request, timeout=30) as reply:
                return json.load(reply)
        except urllib.error.HTTPError as e:
            error = f"the shop answered {e.code}"
            if e.code == 401:
                raise SyncError("the shop refused SHOP_API_TOKEN (401)") from None
            if e.code != 429 and e.code < 500:
                raise SyncError(error) from None
            after = e.headers.get("Retry-After", "")
            wait = min(int(after), MAX_WAIT) if after.isdigit() else wait
        except (OSError, ValueError) as e:
            error = str(e)
        if attempt < TRIES - 1:
            sleep(wait)
    raise SyncError(f"{error}, {TRIES} times in a row")


def sync(conn, url, token, sleep=time.sleep):
    """All pages in one transaction: a failed night leaves the last good state."""
    page, count = 1, 0
    with conn:
        while page is not None:
            reply = fetch(f"{url.rstrip('/')}/orders?page={page}", token, sleep)
            try:
                rows = [(o["id"], o["customer"], o["total_cents"], o["status"], o["created_at"])
                        for o in reply["orders"]]
                following = reply["next_page"]
            except (KeyError, TypeError) as e:
                raise SyncError(f"page {page} is not what docs/shop-api.md describes: {e!r}") from e
            if following is not None and following <= page:
                raise SyncError(f"page {page} points back to page {following}")
            conn.executemany(
                "INSERT INTO orders VALUES (?, ?, ?, ?, ?) ON CONFLICT (id) DO UPDATE SET "
                "customer = excluded.customer, total_cents = excluded.total_cents, "
                "status = excluded.status, created_at = excluded.created_at", rows)
            count += len(rows)
            page = following
    return count
