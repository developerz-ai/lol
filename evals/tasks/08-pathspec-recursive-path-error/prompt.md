# Rename `pathspec.util.RecursionError` to `RecursivePathError`

`pathspec.util.RecursionError` (raised by `iter_tree_entries()` and `iter_tree_files()` when a
symlink loop is found) shadows Python's built-in `RecursionError`, which makes code that
imports it confusing and error-prone. There is a TODO about this in `pathspec/util.py`.

Rename the exception class to `RecursivePathError`, without breaking existing users:

- `pathspec.util.RecursivePathError` is the class; the tree walkers raise it, and its
  `real_path`, `first_path` and `second_path` properties keep working.
- `pathspec.util.RecursionError` remains as a deprecated alias of the same class object,
  and `pathspec.RecursionError` still imports.
- `pathspec.RecursivePathError` is exported from the package, and `__all__` lists
  `RecursivePathError` instead of `RecursionError`.
- Update the docstrings and module docs that refer to the old name, and note the
  deprecation.

Switch the tests in `tests/test_01_util.py` to the new name.
