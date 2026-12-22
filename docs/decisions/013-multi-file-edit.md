# 013 — One `edit` changes many files: `paths`, literal or regex, all or nothing

**Context.** A rename across a codebase, a changed import path, an API that moved: a program of 100k-line PRs is full of mechanical changes that touch hundreds or thousands of files. Through the single-file `edit` that is one read and one edit per file, each a round trip that re-sends the whole context; through `bash` (`sed -i`, `perl -pi`) it bypasses the file-state guard, the ownership check and the protected paths, works one file at a time (a failure leaves half the tree changed), and its quoting is where weaker models fail. A new tool would add a definition paid on every step ([decision 009](009-few-parameterized-tools.md)).

**Decision.**
- `edit` gains three parameters, no new tool: `paths` (a glob, the `glob` tool's syntax and `.gitignore` rules), `regex` on an edit (`old` is a regular expression, `new` may use `$1`), and `dry_run` (count, write nothing). `path` and `paths` are exclusive.
- Any of the three selects the replace mode: every match of every edit is replaced in every file (`all` is implied); files where nothing matches are left alone; a glob that matches no file, or edits that match nowhere, is an error.
- All or nothing. Every new file is staged beside its target and made durable before any is renamed in; a rename that fails puts back the files already replaced. A file saved by someone else while the call runs, one outside `files_owned`, a hard-linked file or two edits overlapping in one file stop the whole call before anything is written.
- A file of the glob that lol never rewrites is not part of the batch (amended 2026-12-21): a protected path (`.git/`, a lockfile), and in regex mode a file over 5 MiB. When it holds a match (or cannot be searched) the result names it with the reason and the command that updates it; the rest goes in. Before, one `package-lock.json` in `**/*.json` refused the whole codemod, and the glob has no way to leave a file out. When nothing but such files match, the call is an error. `path` naming one is refused, as before.
- Files the agent never read, and files that changed since it read them (amended 2026-12-21: these stopped the call), may be changed in this mode: the pattern says exactly what changes, which is the point of a codemod, and the dry run shows how much before it happens. Every changed file is recorded as written in the file state, so a later single-file `edit` needs no read.
- Regex is Boost.Regex behind the same guard as `grep`'s fallback (`regex_guard`), on files up to 5 MiB; bigger files take a literal `old` (found through a mapped view and rewritten as splices, never loaded).
- At most 20,000 files in one call; the result lists the first 20 with their counts and counts the rest.

**Consequences.**
- One call does what took hundreds of steps; its cost is the bytes of the three parameters on every step (reported in the PR that adds them, held by `tests/tools_surface_test.cpp`).
- The single-file mode, its matching ladder and its uniqueness rule are unchanged.
- An interrupted commit (lol killed between two renames) can leave part of the batch in: the window is the renames alone, after every byte is staged and synced.
- An interrupted batch leaves no file of its own behind (amended 2026-12-21): the names of the hidden temp files and backups go to a journal in lol's scratch (`batch/`) before each is made. The journal is locked while its lol lives; the next edit or the next start deletes what an unlocked one names, and only names of lol's own temp form. A journal starts with its own device and inode number: one that came with a checkout, or a copy, has nothing deleted. Nothing is rolled back: the files may have been worked on since.
- From 16 files on, one `syncfs` per file system replaces an `fsync` per file (30.6 s → 0.6 s for 3,000 files on a busy ext4 disk), and one more the `fsync` of each directory after the renames. Same guarantee, every byte on disk before the first rename, on kernels that report write errors from it (5.8 and later); older ones keep the `fsync` per file.

2026-12-18
