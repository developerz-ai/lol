# Add unit tests for `sqlparse.utils.remove_quotes`

`sqlparse.utils.remove_quotes(val)` strips one pair of surrounding quotes from an identifier
string. It has no direct tests. Add a test module `tests/test_utils.py` that covers its
behaviour:

- `None` is returned as `None`.
- A value wrapped in single quotes, double quotes or backticks (`'foo'`, `"foo"`,
  `` `foo` ``) comes back as `foo`: test each of the three quote characters.

Only add tests: do not change anything under `sqlparse/`. The tests must pass with
`pytest tests/test_utils.py`.
