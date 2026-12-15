# Support the uppercase `E`, `G` and `X` format types

`str.format()` has uppercase presentation types `E`, `G` and `X`, but `parse` rejects them, so
text produced by `format()` with those specifiers cannot be parsed back:

```python
>>> from parse import parse
>>> parse("a {:E} b", "a 1.000000E+10 b")
ValueError: format spec 'E' not recognised
```

Add `E`, `G` and `X` as accepted field types. Each one behaves exactly like its lowercase
counterpart (`e`, `g`, `x`) and returns the same Python type:

- `{:E}` matches what `{:e}` matches (exponent in either case, `nan`/`inf` spellings) -> `float`
- `{:G}` matches what `{:g}` matches -> `float`
- `{:X}` matches hex digits of either case, with an optional `0x`/`0X` prefix -> `int`

They must also be treated as numeric types wherever `parse` cares about that (for example
alignment and fill handling), like their lowercase versions.

Document the three new types in the format-type table in `README.rst` and add test cases to
the existing number tests in `tests/test_parse.py`.
