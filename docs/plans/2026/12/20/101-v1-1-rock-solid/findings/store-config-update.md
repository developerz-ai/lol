# Findings: lol.db, sessions, config, install

**SQLite stays.** 15 real processes on one `lol.db`, four killed with -9: no saved message lost, integrity ok; half the saves take under 4 ms on an overloaded box. The rows are about how lol uses it.

## Many lols, one database
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| MP1 P1 | `maintenance.cpp:351`, `db.cpp:70,78` | The daily `VACUUM` of a big database (6 s at 1.2 GB) stops a second lol from starting and drops a usage row → not while another session is live, and only for > 64 MB; read `user_version` before taking the write lock; a busy heavy queue means "still waiting" (`tool_services.cpp:142`, seat process); a failed usage row goes with the next save (seat ui) | a 6 s write lock: open, queue, usage all survive |
| MP7 P2 | `db.cpp:62`, `maintenance.cpp:339-351` | `VACUUM` runs in RAM (923 MB) and leaves a database-sized WAL → `temp_store = FILE` there, `journal_size_limit` 64 MiB, a checkpoint after | WAL ≤ limit |
| MP12 P3 | `session_lock.cpp:93-128` | A probe makes a free session look live (2,280 of 20,000 tries under load) → retry 50 ms; `-c` skips live sessions | constant probe |
| MP8 P3 | `startup.cpp:159` | Machines that only run `lol -p` never finish maintenance → a stamp per job | three short runs |
| SC8, SC13 P2 | `maintenance.cpp:73-95,161-171,285-294` | One unreadable directory, or a clock once ahead, stops cleaning for good → skip and go on; ignore a future stamp | both |
| new | `docs/idea/07-storage.md` | Rule: migrations only add, so an older lol that still runs keeps working. NFS: one warning at open (`statfs`) | upgrade test |

## Sessions and `/resume`
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| MP3 P1 | `sessions.hpp:22`, `sessions.cpp:144` | "Latest 4" by count only: four quick `lol -p` delete a long session; ten windows leave four after a reboot → everything used in the last 7 days stays, then the latest 4. 07 § Retention first | 10 sessions in an hour |
| MP4 P2 | `maintenance.cpp:245` | A missing directory (unmounted, moved) deletes its sessions at once → after 7 days absent, and only while its parent exists | day 1, day 8 |
| MP5 P2 | `sessions.cpp:291` | Kept runs past the 4th cannot be reached → `latest()` returns all that is kept; the picker scrolls; `-r N` counts up to that | 6 runs |
| MP6 P2 | `session.cpp:1037-1045` (seat ui) | Resume with a model that is gone: 404 without a way out → the default, with a notice; `-m` is stored | e2e |

## Config, CLI, install
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| SC12 P1 | `cli.cpp:139-186` | `lol -m $EMPTY -p fix` opens the REPL; `-r 5` becomes a paid prompt → a value that is empty or starts with `-` is an error; so is a lone number out of range; `--flag=value` works | rows in `cli_test` |
| SC3 P2 | `config.cpp:422-481` | Saving replaces a symlinked `config.toml` and drops comments → write the target; keep a `.bak` | symlink |
| SC4 P2 | `init.cpp:168-190` | Names it cannot save are found at the end, and everything typed is lost → check when typed | `search`, `Mar` |
| SC9, SC10 P2 | `db.cpp:23-46` | Database errors name no file and no fix; the "damaged" advice loses the WAL → path and command per code; move all three files | each code |
| SC5, SC11 P2 | `install.sh:84,118,132,152` | Fails where `/tmp` is noexec; leaves a partial file; a read-only `.bashrc` skips `lol init`; `0.2.0` without `v`; no `awk` → verify in the install directory; a `main` function | each |
| SC15-16 P3 | `init.cpp` `EchoOff`, `update/replace.cpp` | Ctrl-C at the hidden key leaves no echo; a stage file with our own pid blocks an update | both |
| SC14 P3 | `log.cpp` | Lines before the log opens are lost → keep and write them | reaper line |
