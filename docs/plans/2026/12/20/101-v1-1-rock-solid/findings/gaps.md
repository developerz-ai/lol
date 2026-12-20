# Findings: the gaps between areas (sweep 3, GX)

Method: the debug build of `a29bb59`, run as a user would with `lol -p` against a scripted fake Anthropic provider, in a scratch HOME. "repro" = seen on that binary. The sweep was cut short: read § Not covered before relying on it.

## Text that is not UTF-8 (same root as FT1/PR1, other doors)
The planned fix for FT1 ([urgent.md](urgent.md), PR 1, not built yet) sits at the request encoder and at the store write. These rows are the other doors to those two boundaries, so test the boundaries:

| ID | Where | Problem → hint | Test |
|---|---|---|---|
| GX1 P1 repro | `dialect_util.hpp:88` (the encoder), `agent/context.cpp` (instructions, skills index, `git: branch` line) | One Latin-1 byte in `CLAUDE.md`, in a skill's `description:`, or in the branch name puts invalid UTF-8 in the system prompt: every request is refused (`400 … not valid JSON`), exit 2; lol cannot run in that repo at all → make text valid once where the request is encoded (replace bad bytes with U+FFFD), for system and messages alike: the same fix as FT1 | e2e: a repo whose `CLAUDE.md` holds `caf\xe9` answers `hi`; the same for a skill description and a branch name |
| GX2 P1 repro | `app/input.cpp:80` (stdin), `cli.cpp` (argv), `session.cpp:1023` | `printf 'caf\xe9' \| lol -p x`, or a Latin-1 argv prompt: exit 2, and the session row is saved with the bad bytes, so `lol -c` then fails with `session 1 message 1: syntax error` until a new session hides it → validate the prompt at the boundary (replace, and say so on stderr); resume repairs a row it cannot parse instead of refusing | piped Latin-1: exit 0; `-c` afterwards: exit 0 |
| GX3 P2 repro | `tools/glob.cpp` | `glob *` in a directory holding a file named `bad\xff\xfe.txt`: the same refused request (covered by FT1's encoder and store fix; listed so the test names glob) | glob over a non-UTF-8 name: the next request is valid JSON |
| GX4 P3 repro | `tools/glob.cpp` | A file name with a newline prints as two paths (`new` / `line.txt`) → escape control bytes in listed paths (`new\nline.txt`), as `git status` does | one path per line for such a name |

## Resume and where it runs
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| GX5 P2 repro | `session.cpp:352` (`cwd_(launch_.cwd)`), `store/sessions.cpp:232` | `lol -c` takes the newest session of the repo and runs it in the caller's directory, not the session's: started in `sub/deep`, continued from the root, the history's `b.txt` is now "does not exist"; the row keeps the old `cwd` → when the stored cwd still exists inside the same repo, run there; else one reminder "the working directory was X, now Y" | start in a subdir, `-c` from the root: `pwd` is the subdir and a relative `read` works; the subdir removed: the reminder is in the request |
| GX6 P3 repro | `store/sessions.cpp:242` | `sessions.branch` is empty for every session (on `main`, in `lol -w x` too) → fill it, or drop the column; `/resume` could show it | row of a session on `main` says `main` |
| GX7 P3 repro | `store/sessions.cpp:30` | `sessions.tokens_subs` stays 0 after a run with two workers, while the `status` event says `tokens_subs: 1000`: a resumed session shows less than was spent → add the workers' usage to the row when they report | row equals the last `status` event |

## Strange repos
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| GX8 P2 repro | `subagents.cpp:1365-1377`, `app/worktree.cpp` (prune), spec 06:12 | `task {worktree: "wt1"}` whose worker commits nothing: the result says "its worktree was not needed", and the worktree and branch `lol/wt1` stay after the run; spec 06 never prunes "a branch with no commits of its own", so they pile up and count toward the live-worktree cap → remove at the end of the run a worktree that is clean, unlocked and has no commit of its own (nothing can be lost) | after such a run `git worktree list` has one line |
| GX9 P2 repro | `app/worktree.cpp` (add) | In a repo with a submodule, a worker's worktree has an empty `sub/`: its reads, greps and builds miss that code, with no hint → after `git worktree add`, `git submodule update --init` when `.gitmodules` exists (same time budget as setup), or say so in the task result | worktree of a repo with a submodule holds `sub/s.txt` |
| GX10 P2 repro | `tools/walk.cpp`, `tools/read.cpp` | `$HOME` as the repo (a dotfiles repo): `glob`/`grep` walk `~/.lol/` (`lol.db`, `-wal`, locks, logs), `grep sk-` and `read .lol/config.toml` hand lol's own provider keys to the provider, `git add -A` stages the db and the lock files (the commit guard does stop the key: seen) → the walker and `read` skip lol's state dir wherever it lies; add it to `.git/info/exclude` when it is inside the repo | HOME = repo: glob lists no `.lol/`, `git status` shows none |
| GX11 P3 repro | `app/headless.cpp` | A provider error of a `-p` run is printed on stdout, stderr is empty; `lol -p ''` and an empty stdin without a prompt exit 1 with no output at all → errors on stderr (stdout is the report), one line for the empty prompt | `lol -p '' 2>&1` names the cause |

## Checked and fine (seen on the binary)
- A small fix, a failing check then a fix (judge `not_met` → continue → `met`), two background workers on disjoint files: exit 0; afterwards no process (a worker's `sleep 97 &` is gone), no worktree, clean `git status`, `procs`, `heavy_slots` and `heavy_queue` empty.
- No commits yet, detached HEAD, shallow clone, bare repo, no `.git`, no `git` on PATH, a read-only checkout, a repo inside another repo's `tmp/`, names with spaces or a leading dash (`-dash.txt`, `--help`): tools work or refuse with a clear line; nothing crashed.
- `-c` from a subdirectory or through a symlinked path finds the session; a hand-made linked worktree has its own scope ("no session to resume here"); `lol -w x -c` continues the worktree's session, `lol -c` the checkout's.
- Images are not stored: the resumed result reads "image not kept in the session: read the file again to see it".
- Resume of 20,005 messages (17 MB): 3.4 s on the debug build, one request.
- `-p` with stdin: an open pipe waits and says so on stderr; over 8 MB is refused with the fix; a NUL byte passes; without a terminal the REPL refuses with the fix.
- `scores.cpp`, `auto_staff.cpp` read whole: no defect found.

## Not covered
- TSan/ASan: the scratch TSan build (4 jobs) was stopped at 51 of 196 files when the sweep was cut; no sanitizer result.
- kill -9 inside a compaction (the attempt missed the window; an ordinary compaction and the resume after it were fine).
- `staffing.cpp`, `run_board.cpp`, `catalog.cpp:500-980`: not read.
- ENOSPC, two lol processes editing one repo, 200k files, `--max-cost` with parallel agents.
- Everything interactive: `/clear`, `/resume`, `/model` mid-run, Esc, hot reload, a queued line during compaction and failover, a worker's provider going down, a background command ending during compaction.
- Whether a real provider refuses the invalid UTF-8 bodies of GX1-3 (the fake applies the documented rule).
