# Findings: the dev loop (measured 2026-12-21, 8-core box, GCC 16 debug, other agents' work queued through heavy)

Numbers are wall time on a shared box: compare them with each other only.

| Step | Now | Where the time goes |
|---|---|---|
| `bin/setup` (warm) | 2.4 s | fine |
| `bin/doctor` | 18.2 s, 7 FIX lines (15 GB of `build/fx-*` seat build dirs, two stale toolchain paths) | fine: it reports what to clean |
| no-op rebuild (`ninja -C build/debug`) | 0.1 s ninja, 1.2-1.7 s through heavy | fine |
| `bin/test` (fast tier, 2,316 cases) | 62-66 s (tests 62 s) | sum 443 s over 8 jobs; long poles codemod 22 s, `bench_kernels_summary` 20 s, edit budget 12 s, task Esc 10 s (started **last**: no usable cost data) |
| `bin/test -L store` | 20 s (tests 15 s) | the stress case alone 13-18 s |
| `bin/check src/lol/store/kv.cpp` (scoped gate) | **54 s**: clang-tidy 34 s, tests 14 s, the rest 6 s | tidy is 63 % |
| one `.cpp` edit → `lol_tests` relinked | **16.8 s**: compile `kv.cpp` 5.7 s, **archive `liblol_core.a` 8.3 s**, link 1.5 s | the archive is rewritten whole on every edit |
| one test `.cpp` edit → relinked | 6.6 s | |
| one header edit (`store/db.hpp`, 30 TUs) | **74 s**: `app/session.cpp` alone 64 s | heavy TUs |
| full ctest (`-j12`, 2,675 cases) | 145 s | e2e 289 cases sum 722 s; unit 2,386 sum 748 s |

| ID | Where | Problem → hint | Number |
|---|---|---|---|
| DE1 P1 | `cmake/speed.cmake` | `liblol_core.a` is a full archive rebuilt on every source edit → a thin archive in debug (`ar qcT`): the objects stay where they are. Prior measurement on a copy: 7.6-9.7 → 3.5-4.8 s (`docs/plans/2026/12/20/101-v1-1-rock-solid/findings/devex-ci.md` § Speed levers) | edit loop 16.8 → est. ~10 s |
| DE2 P1 | `bin/tidy`, `bin/check <paths>` | The scoped gate tidies the touched file every run, also when an agent reruns it with that file unchanged: 34 s of 54 s → the tidy cache of [ci.md](ci.md) CI4, kept in `~/.cache/lol-tidy` for every checkout and worktree | rerun 54 → est. ~20 s |
| DE3 P1 | `CMakeLists.txt:250-253` | `bench_kernels_summary` (label `bench`) runs in `bin/test`'s fast tier: 18-23 s on a debug build, the second-longest case → label it `slow` too (the gate still runs it) | −20 s pole |
| DE4 P2 | unit tests | Fast-tier sum 443 s: the waits and disk cases of [tests.md](tests.md) § 1 plus 1,417 cases under 0.1 s (76 s of process start) → fakes for the waits, tmpfs `TMPDIR`, `COST` for the long ones | `bin/test` 62-66 → est. ~35 s |
| DE5 P2 | repo root | No `compile_commands.json` at the root (ignored) and no `.clangd`: clangd finds no database under `build/debug` → a tracked `.clangd` with `CompilationDatabase: build/debug` | zero-config editor |
| DE6 P2 | `~/.cache/ccache` | 5.0 of 5.0 GiB, 7,496 cleanups, 63 % lifetime hit rate: debug, asan, tsan, release and four `build/fx-*` seat trees evict each other → `bin/doctor` notes a full cache with many cleanups and prints `ccache -M 20G` (the user's call; nothing sets it silently) | |
| DE7 P3 | heavy TUs | Debug compile: `app/session.cpp` 64 s, `tools/web/look.cpp` 57 s, `tests/tools_look_test.cpp` 51 s, `tests/tools_fetch_test.cpp` 44 s, `agent/subagents.cpp` 35 s. Preprocessed size is not the cause (session 254k lines, of which libstdc++ 150k, Asio 42k; `store/kv.cpp` is 108k lines and compiles in 5.7 s): template and coroutine instantiation is → **deferred** to its own plan (a refactor of product code); measure with Clang's `-ftime-trace` first | a header edit 74 s |
| DE8 P3 | `cmake/pch.cmake:1-19` | PCH measured slower on this tree (230 vs 162 s cold) → **not acted on** | |
| DE9 P3 | `docs/idea/12-architecture.md` § Limits | Unity builds refused (anonymous-namespace collisions, a batch recompiles on any edit) → **not acted on** | |
