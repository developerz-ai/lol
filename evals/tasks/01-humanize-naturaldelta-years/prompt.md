# `naturaldelta` truncates years instead of rounding them

For deltas of two years or more, `humanize.naturaldelta` drops the fractional part of the
year count instead of rounding it, so the output is off by one for most of the second half
of every year:

```python
>>> import datetime as dt, humanize
>>> humanize.naturaldelta(dt.timedelta(days=365 * 2.6))
'2 years'   # expected '3 years'
>>> humanize.naturaldelta(dt.timedelta(days=365 * 2.9))
'2 years'   # expected '3 years'
```

Expected: the year count is rounded to the nearest whole year (365 days per year), so
`365 * 2.4` days reads "2 years" and `365 * 2.6` days reads "3 years". Large values keep their
thousands separator ("1,141 years"). Outputs for deltas under two years ("a year",
"1 year, 3 months", ...) must not change.

Fix it in `src/humanize/time.py` and add regression cases to the existing `naturaldelta` tests.
