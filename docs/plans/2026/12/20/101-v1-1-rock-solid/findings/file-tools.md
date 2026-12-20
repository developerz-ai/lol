# Findings: file and search tools

| ID | Where | Problem → hint | Test |
|---|---|---|---|
| FT4 P1 | `edit.cpp:862,843-977`, `fs.cpp` `FileBatch::commit` | A codemod silently overwrites what the user saved while it staged (7 s for 1,500 files, 21 s for 3,000; seen in the binary) → `stage` takes the `FileStamp` read before the content; `commit` compares it just before its own `link` (which moves ctime), then renames; a mismatch undoes the batch and names the file | change a file between stage and commit |
| FT5 P1 | `edit_match.cpp:340-346` | A deletion that failed is reported "already applied … nothing to do", so the model moves on → no such claim when `new` is part of `old` or matches twice; show the nearest lines | deletion with a wrong quote |
| FT6 P2 | `edit_match.cpp:286`, `edit.cpp:166` | The whitespace rung writes `new` with the wrong indentation; the result only says "check the result" → shift it by the uniform difference, else refuse with numbered lines | Python body; tabs/spaces mix refused |
| FT8 P1 | `index_git.cpp:73` | "Dubious ownership" (a mounted checkout in a container) kills `grep` and `glob` → walk instead, with git's `safe.directory` command as a note | `GIT_TEST_ASSUME_DIFFERENT_OWNER=1` |
| FT9 P1 | `grep.cpp:601` | Files over 5 MiB are skipped without a word when rg runs → say how many, as the fallback does | 6 MB file, both engines |
| FT10 P2 | `grep.cpp:166,745` | A bad regex loses its reason → show rg's `error:` line; look-around: name `rg -P`; open group: say escape it | both patterns |
| DZ2 P2 | `grep.cpp:3,529` | A cut result is a random 200 called "the first" → per-file counts, then matches spread in path order | two runs byte-equal, every file named |
| FT29 P3 | `grep.cpp` | The path repeats on every line → group by file (−25 % bytes). 15 § 3 first | golden |
| FT14 P2 | `edit.cpp:772` | Regex replacement eats `\d`, `$5`, `\n` → expand only `$1 ${1} $& $$`; keep CRLF | those inputs |
| FT15 P2 | `edit.cpp:1033` | One lockfile in a glob refuses the codemod → skip protected files and say so ([decision 013](../../../../../../decisions/013-multi-file-edit.md) first) | `*.json` |
| FT16 P2 | `edit.cpp:947` | An edit that matched nothing goes unreported → count per edit | two edits, one absent |
| TS11 P2 | `edit.cpp:965` | `dry_run` approves what then fails → the same `plan()` for both | 2 matches |
| FT17, FT26 P2 | `fs.cpp:336` | Kill -9 leaves thousands of hidden temp files; one fsync per file → journal the batch in scratch and sweep it at the next start; write all, `syncfs`, rename | kill -9 mid-batch; 3,000 files < 3 s |
| FT18 P2 | `fs.cpp:352` | A directory that refuses fsync turns a success into an error → success with a note | mode 0300 |
| FT27 P2 | `fs.cpp:329` | Owner, ACL and xattrs are lost → best-effort copy | xattr |
| FT19, FT25 P2 | `grep.cpp:863` | `refs` misses `empty?`, `save!`, `$x`; `foo;$` misses CRLF → `\b` only beside a word character; `--crlf` | each |
| FT20 P2 | `write.cpp:77,127` | `write` refuses a YAML of status codes and a JSDoc with "..." → prefixes must count up by one; the ellipsis must start or end the comment | both files |
| FT21 P2 | `edit_match.cpp` | The typographic rung flattens the file's curly quotes → keep the file's bytes where `old` and `new` agree | JS string |
| TS13 P2 | `read.cpp` | A negative offset silently reads page 1 → count from the end (+71 B of schema) | `offset: -20` |
| TS1b P0 | `read.cpp` | A picture over 8,000 px a side goes out and is refused → read width and height from the header; say how to cut it; fill `Image` for seat loop | 1280×9000 PNG |
| TS12 P2 | `read.cpp` | Scanned PDF, BMP, notebook: empty or raw → the next command to run; a notebook as its cells | each |
| FT30-33 P3 | `walk.cpp:491,1018`, `glob.cpp`, `read.cpp` | BOM in `.gitignore`; the user's global ignore; `info/exclude` in linked worktrees; symlinked `CLAUDE.md` unseen by `glob`; ~~a line cut at 2,000 without saying so~~ struck: `read` already says `… [line cut at N of M chars]` (read.cpp `append_line`) | one each |
