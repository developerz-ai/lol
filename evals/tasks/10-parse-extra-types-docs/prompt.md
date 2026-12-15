# Docs: explain how `extra_types` works

The "Custom Type Conversions" section of `README.rst` says you can "pass in a dictionary of
type conversion information to `parse()` and `compile()`", but never names the parameter or
says what the dictionary contains. Users keep asking how to use it.

Improve that section:

- Name the parameter: `extra_types`. Say which entry points accept it: `parse()`,
  `search()`, `findall()`, `compile()` and the `Parser` class.
- Explain the mapping: each key is the type name used after `:` in a format field, each
  value is a callable that converts the matched text.
- Show that it can be passed as the keyword `extra_types={...}` (update the existing
  `shouty` example to use the keyword) or positionally.
- Add a worked example for underscore-delimited fields, e.g. a format like
  `{model:Identifier}_{scenario:Identifier}` matching `CNRM-CM5_rcp45`, using
  `with_pattern` with a pattern that allows letters, digits and hyphens but not the
  underscore (unlike `:w`). Show both a match and a non-match.

All examples are doctests: `pytest --doctest-glob=README.rst README.rst` must pass.
