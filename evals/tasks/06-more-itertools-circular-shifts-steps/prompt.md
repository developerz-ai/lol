# `circular_shifts()`: add a `steps` argument

`more_itertools.circular_shifts(iterable)` returns every rotation of the input, each shifted
one place to the left. Add an optional `steps` argument: `circular_shifts(iterable, steps=1)`.

- `steps` is the number of places each successive tuple is rotated to the left; a negative
  value rotates to the right. The default `1` keeps today's output.
- The first tuple is always the input itself. Stop once the rotations would repeat, so the
  result has `n // gcd(n, steps)` tuples for an input of length `n`.
- `steps=0` raises `ValueError`.

Examples:

```python
>>> list(circular_shifts(range(4)))
[(0, 1, 2, 3), (1, 2, 3, 0), (2, 3, 0, 1), (3, 0, 1, 2)]
>>> list(circular_shifts(range(4), 2))
[(0, 1, 2, 3), (2, 3, 0, 1)]
>>> list(circular_shifts(range(5), steps=-2))
[(0, 1, 2, 3, 4), (3, 4, 0, 1, 2), (1, 2, 3, 4, 0), (4, 0, 1, 2, 3), (2, 3, 4, 0, 1)]
```

The result may be returned as a list or yielded lazily: callers will wrap it in `list()`.
Update the docstring with examples and add tests to `CircularShiftsTests` in
`tests/test_more.py`.
