# 06 — runtime speed and efficiency

Depends on: 01. Owns:
- `src/lol/tools/{fs,read,walk,grep}.*`
- `src/lol/guards/**`
- `src/lol/app/startup.*`
- `src/lol/app/session.cpp:1220-1235` (maintenance only) and `src/lol/app/repl.cpp:240-255`
- `src/lol/store/maintenance*`
- `src/lol/net/**` (pre-warm)
- `tests/tools_fs_*`, `tests/tools_walk_*`, `tests/guards_test.cpp`, `tests/net_*`

## Steps
Measure each step before and after. `bin/mem` and `bench/` numbers go in the PR body.

1. **`read` through mmap.**
   - Files over 1 MiB are read through an RAII `mmap` view and paged by offset/limit. Nothing is copied into a `std::string` (`tools/fs.cpp:44-66`).
   - Grep's fallback reads the same way.
   - `kMaxReadBytes` (`fs.hpp:48`) is replaced by the page limit.
   - Test: reading a 200 MB file keeps peak RSS under 25 MiB plus one page.
2. **Connection pre-warm.**
   - At start, in the background, resolve and TLS-connect to the default provider's host. The first request reuses that connection.
   - It is cancelled with the run (`app/startup.hpp:20`; spec `16:64,105,150`).
   - The pre-warm on/off result goes in the bench: first token and wall time of the first request against a real host.
3. **Parallel walk.**
   - A work-stealing walk runs on the blocking pool, with gitignore semantics unchanged (`tools/walk.cpp:381`; spec `16:119`).
   - Keep it only if `glob`/`grep` over this repo and a 100k-file fixture is at least 1.5× faster. Otherwise slice 01 drops the line from the spec.
4. **Maintenance.**
   - It runs at `SCHED_IDLE` and checks its `stop_token` between jobs.
   - Exit interrupts a running `VACUUM` with `sqlite3_interrupt` instead of joining it (`startup.hpp:46`, `session.cpp:1227`, `repl.cpp:248`).
   - Test: exit returns in under 200 ms while maintenance runs.
5. **Dead code.** Delete `guards::ensure_git_excludes` (`guards.hpp:109`, `guards.cpp:2117`) and its test (`tests/guards_test.cpp:510`).
6. Fix the stale header comment at `tools/read.cpp:1`.

## Tests
- `ctest -R 'mmap|walk|maintenance|prewarm|guards'`.

## Done when
- The tests above pass, along with `bin/check src/lol/tools src/lol/guards src/lol/net`.
- `bin/mem` reports no leak.
- The RSS budgets hold under `bench/run.sh`.
