# Replace the global `PRESERVE_WHITESPACE` with an argument to `tabulate()`

Whether `tabulate` keeps leading/trailing whitespace in cell data is controlled today by the
module-level constant `tabulate.PRESERVE_WHITESPACE`. Callers have to mutate global state to
change it, which leaks between calls and is not thread-safe.

Refactor it into a keyword argument:

```python
tabulate(rows, headers, preserve_whitespace=True)
```

- `preserve_whitespace` defaults to `False`, so default output is unchanged.
- Pass the value down through the column-alignment helpers instead of reading a global.
- Remove the module-level `PRESERVE_WHITESPACE` constant.

Example: with headers `["h1", "h2", "h3"]` and row `["  foo", " bar   ", "foo"]`,
`preserve_whitespace=True` keeps `"  foo"` and `" bar   "` as they are, while the default
strips them to `"foo"` and `"bar"`.

Update the existing whitespace test in `test/test_output.py` to use the argument instead of
setting the module attribute.
