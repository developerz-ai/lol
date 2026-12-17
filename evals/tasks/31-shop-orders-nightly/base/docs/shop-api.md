# Shop API

`GET {SHOP_API_URL}/orders?page=N`, header `Authorization: Bearer <token>`. Pages start at 1.

    {"orders": [{"id": "A-1001", "customer": "Ada", "total_cents": 1250, "status": "paid",
                 "created_at": "2026-05-01T09:30:00Z"}],
     "next_page": 2}

- `next_page` is `null` on the last page.
- An order can change after it was created: `status` and `total_cents` do.
- 429 means too many requests; `Retry-After` gives the seconds to wait. Short 502s happen.
- 401 means the token is wrong or expired.
