# 108 — v1.15: the files window shows the rest

**Goal (owner, 2026-12-28):** "other file viewers etc", and everything merged, deployed and released.

**Context.** v1.14 draws pictures, PDF, Word, 3D, video, sound, Markdown and SVG (plan 107, L19). What an agent leaves on a server is as often a table, a notebook, a database or an archive: those could only be downloaded, or read as their raw text.

## Rows
| Row | Seat | What is wrong today | What closes it |
|---|---|---|---|
| V1 | grid, csv, xlsx | a CSV is raw text up to 256 KB, an Excel file nothing at all | rows and columns with a head that stays, sheets as tabs, dates and money as Excel shows them; only the rows in sight are drawn |
| V2 | sqlite | a database can only be downloaded, whole | its tables, read by the page from the parts it needs; what stands only in the `-wal` file counts, or the newest rows of a live database would be missing without a word |
| V3 | archive | nobody sees what is in a zip or a tar | its files as a tree, each opened in place when it is text or a picture |
| V4 | notebook | a notebook is a wall of JSON | its cells and outputs as a document; HTML and scripts in it are never run |
| V5 | font | a font is a name | how it looks, what it covers, a field for one's own words |
| V6 | state | `bin/state` calls the nightly red without saying that the same jobs have passed on a later commit, and lists flaky tests that are mended | a line that says so, from a run that had all of the nightly's jobs |
| V7 | coordinator | v1.14.1's numbers are not in the README | `bench/from-release.sh v1.14.1` |

## Decisions
- **No new dependency.** SheetJS, sql.js and their like are 0.3 to 1.2 MB each, run code of others over hostile bytes, and want the whole file. Each reader here is some hundred lines against the format's spec, and asks for the parts it needs over a line that the terminals share.
- **One grid for all rows.** Readers know files and draw nothing (`grid/book.ts` is the contract), so a CSV, a sheet and a table behave alike.
- **HTML files stay text.** To draw one is to run a stranger's page, or to show it broken without its scripts; the browser is one download away.
- 7-Zip, RAR, xz, bzip2 and zstd are named, not opened: a browser unpacks none of them.

## Gate
`bin/check` by CI's legs; the web gate (`bun run verify` in `web/`) with the browser tests over files made for it, hostile twins among them. A reviewer per reader of a hostile format.
