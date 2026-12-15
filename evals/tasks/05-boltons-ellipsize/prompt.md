# Add `strutils.ellipsize()`: word-boundary-aware truncation

Add a new public function to `boltons/strutils.py` (and to its `__all__`):

```python
ellipsize(text, max_len=160, *, ellipsis='…')
```

It shortens `text` to at most `max_len` characters, **ellipsis included**, without breaking
words. Required behaviour:

- Text whose length is `<= max_len` is returned unchanged (`ellipsize('Hello, World!', 13)`
  -> `'Hello, World!'`).
- Otherwise cut at the last space that leaves room for the ellipsis, then append the
  ellipsis: `ellipsize('The quick brown fox jumps', 16)` -> `'The quick brown…'`.
- Strip trailing whitespace and sentence punctuation (`, ; : ! ? .`) at the cut:
  `ellipsize('Beautiful is better than ugly. Explicit is better.', 31)` ->
  `'Beautiful is better than ugly…'`.
- A `.` between two digits is a decimal point, not punctuation, so numbers stay whole:
  `ellipsize('rates around 6.5% this week', 20)` -> `'rates around 6.5%…'`.
- If there is no usable space, hard-cut: `ellipsize('antidisestablishmentarianism', 10)` ->
  `'antidises…'`.
- A custom `ellipsis` works: `ellipsize('The quick brown fox jumps', 18, ellipsis='...')` ->
  `'The quick brown...'`.
- The result is never longer than `max_len`, for any `max_len`.
- `max_len <= len(ellipsis)` raises `ValueError`.
- The default ellipsis is the single character U+2026 (`…`).

Give it a docstring with doctest examples in the style of the module, and add tests to
`tests/test_strutils.py`.
