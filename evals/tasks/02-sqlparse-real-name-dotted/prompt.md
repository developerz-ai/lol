# `get_real_name()` returns the wrong component for names with more than two dotted parts

For a qualified identifier, `get_real_name()` should return the object name: the component
after the **last** dot. It works for two parts but returns an intermediate component as soon
as there are three or more:

```python
>>> import sqlparse
>>> ident = sqlparse.parse("db.schema.tbl.col")[0].tokens[0]
>>> ident.get_real_name()
'schema'    # expected 'col'
>>> sqlparse.parse("x.y.z AS w")[0].tokens[0].get_real_name()
'y'         # expected 'z'
```

Expected:

- `get_real_name()` and `get_name()` return `'col'` for `db.schema.tbl.col`; for `x.y.z AS w`,
  the real name is `'z'` and the alias stays `'w'`.
- `get_parent_name()` keeps its current behaviour: it still returns the first component
  (`'db'` above).
- Two-part names (`a.b` -> `'b'`) and qualified function calls (`mydb.sch.func(1)` -> `'func'`)
  keep working.

The method lives in `sqlparse/sql.py`. Add a regression test in `tests/test_parse.py`.
