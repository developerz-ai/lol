# `TLRUCache` keeps a stale value when a key is overwritten with an already-expired value

`TLRUCache` skips storing an item whose time-to-use is not in the future. When that key
already holds a value, the assignment is silently ignored and the cache keeps returning the
old value, which breaks the mapping contract that `cache[key] = value` either stores `value`
or leaves the key absent:

```python
>>> from cachetools import TLRUCache
>>> ttu = lambda key, value, now: now + value     # value 0 => expires immediately
>>> cache = TLRUCache(maxsize=2, ttu=ttu, timer=fake_timer)   # a timer that stands still
>>> cache[1] = 5
>>> cache[1] = 0          # dead on arrival
>>> cache[1]
5                         # expected: KeyError, the key is gone
```

Expected: when the new value is already expired and the key exists, the existing entry is
removed. Afterwards `1 not in cache`, `cache.get(1)` is `None`, `len(cache)` and
`cache.currsize` are `0`, and iterating the cache yields nothing. Assigning an expired value
to a key that is not in the cache stays a no-op, and the cache's internal expiry bookkeeping
must stay consistent (no dangling entry for the removed key).

The code is `TLRUCache.__setitem__` in `src/cachetools/__init__.py`. Add a regression test
to `tests/test_tlru.py`.
