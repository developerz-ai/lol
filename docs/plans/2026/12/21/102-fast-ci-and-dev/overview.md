# 102 — fast CI and dev loop: fakes instead of waits, ASan e2e once, a tidy cache

**Goal (owner, 2026-12-21):** "fast efficient CI/CD, faking, mocking, stubbing — so fast tests; same for the dev env: efficient, great tools, configs." As few PRs as possible: **one**.

**Context.** Lands after PR #140 (plan `docs/plans/2026/12/20/101-v1-1-rock-solid/`, whose `03-devex-ci.md` already moved bench/format/scripts out of clang-19, added Catch2 shards, the `ci-scope` leg picker, the vcpkg clone cache and the verdict reuse on main). Everything here was measured on #140's head `435997d`; it builds on that, it does not redo it. The spec is `docs/idea/12-architecture.md` § Build speed, § CI (efficient), § Limits and `docs/idea/00-thesis.md` § Limits.

**Findings:** [findings/ci.md](findings/ci.md) (CI legs, stage by stage) · [findings/tests.md](findings/tests.md) (every wait in the tests, the two flakes, the soak) · [findings/dev-env.md](findings/dev-env.md) (the inner loop).

## Where the time goes, in one table

| What | Now (measured) | After (est.) | Lever |
|---|---|---|---|
| Typical code PR, wall | 399-511 s, median 444 s (7.4 min, before #140); long pole now gcc-14: ~37 s setup + 238-321 s `bin/check`, of it e2e 140-219 s | ≤ 4.5 min | D1, D2, D3, D5 |
| Big-change PR (#140), wall | 19.5 min: tidy legs 909-1150 s (scope = all because CMake changed) | ~10 min (then bound by the 593 s cold ASan build) | D4 |
| Nightly | 21.7-31.1 min (tidy 907-1363 s per leg) | ≤ 10 min warm, given up on 2026-12-22: its tidy legs read no cache (17-25 min) | D4 |
| `bin/test` | 62-66 s | ~35 s | D3, D5, D7 |
| `bin/check <one .cpp>` rerun | 54 s (tidy 34 s) | ~20 s | D4 |
| one `.cpp` edit → `lol_tests` | 16.8 s (archive 8.3 s) | ~10 s | D6 |

## Decisions (each with its why)

| ID | Decision | Why | Saving (est. unless marked) |
|---|---|---|---|
| D1 | `e2e` becomes its own `bin/check` stage (built by the asan stage's build). PR legs: clang-19 `--only format,asan,e2e`, gcc-14 `--only asan`, tsan as now; the nightly and a run by hand add a `gcc-14-e2e` leg | The same 289 e2e cases run under ASan twice and under TSan once; gcc's ASan runs them 1.75× slower (815 s vs 464 s summed, measured). ASan's compiler-dependent verdict (warnings, `-Werror`, UBSan) stays on both compilers through the unit tests; GCC (the release compiler) still grades e2e every night | gcc-14 leg 238-321 → ~150 s; the long pole moves to clang-19 (~210 s) |
| D2 | The `[soak]` case runs 90 steps in the gate (`LOL_SOAK_STEPS` default), 300+ stay with `bin/soak`; it leaves TSan's selection; the replay case becomes one ctest entry per fixture; the scale case shrinks 5× with its window | The soak is 300 real steps, CPU-bound (45.6 s alone: 22.7 user + 14.3 sys, measured), run 3× per PR; replays run 11 fixtures in turn in one entry | clang e2e 126 → ~85 s; TSan 115 → ~75 s |
| D3 | Every real wait in a unit test goes behind a parameter or a fake: `sync_dir`'s sync, `WalkOptions::ahead`, the SQLite busy timeout, the hub's list/pool waits, the bash silence clock, key deadlines; long cases get a `COST` so they start first; cases still ≥ 4 s get `[slow]` | [tests.md](findings/tests.md) § 1: the waits are timers waited out on purpose and disk flushes; a fake proves the same branch was taken without the wall time | fast-tier sum 443 → ~250 s; asan unit 44-122 → ~40-70 s |
| D4 | A clang-tidy result cache: key = hash of the preprocessed TU + the raw bytes of the source and every project header it includes (comments carry `NOLINT`, and preprocessing strips them: removing one must miss the cache) + the full command + every `.clang-tidy` + `clang-tidy --version` + the filter's source; a hit is a clean result only; `~/.cache/lol-tidy` locally (all checkouts), `actions/cache` per tidy shard in CI (main's scope only for main); shards by a stable hash of the path | Tidy costs 9× the compile (48.9 vs 5.4 s for `store/kv.cpp`, measured), spread over 237 checks: no check to drop. Preprocessing costs 0.5-2.2 s. Clean results of unchanged TUs are pure repeats | tidy legs on an all-scope run 909-1150 → ≤ 120 s when TUs are unchanged; scoped rerun 34 → ~1 s |
| D5 | Test runs (`bin/test`, `bin/check`, CI) set `TMPDIR` to a per-run directory on tmpfs (`/dev/shm`) when it is writable and allows exec, else `tmp/lol/` as now; removed by its owner at the end | The disk cases measured 137 → 88 s summed, codemod 11 → 1.5 s, write cases 6.9 → 0.03 s; e2e showed no gain and no loss | as measured |
| D6 | Debug only: `liblol_core.a` is a thin archive | The archive is rewritten whole on every edit: 8.3 s of a 16.8 s loop | ~−5 s per edit |
| D7 | `lol_bench_kernels` links only the SIMD kernels; `bench_kernels_summary` also gets label `slow`; the eval harness runs one process per test file, 4 at a time | 72 s of the bench leg rebuild all of `lol_core` in release LTO for one bench; the summary is a 20 s pole of `bin/test` | bench leg 244 → ~120 s; `bin/test` −20 s pole |
| D8 | A tracked `.clangd` points clangd at `build/debug`; `bin/doctor` notes a full ccache (5.0/5.0 GiB, 7,496 cleanups here) and prints `ccache -M 20G` | Editors work with no setup; the cache thrash is the user's to fix, never set silently | |
| D9 | The two flakes are fixed at their cause, not retried: walk gets `WalkOptions::ahead` + a latch instead of a 300 ms sleep and a derived bound; the REPL waits 2 s (not 300 ms) for the rest of a started escape sequence, and the paste test waits for "lol read it" instead of sleeping | [tests.md](findings/tests.md) § 3: a 120k-file fixture against ctest's 120 s timeout and a check-then-act margin found by trial; a writer late by > 300 ms turns a paste mark into keys | 2 flakes → 0 |

## Not doing (and why)

- **Unity builds**: refused in `docs/idea/12` § Limits. **PCH**: measured slower (`cmake/pch.cmake:1-19`).
- **Dropping tidy on PRs or loosening a check**: the scope is already changed files + includers; the cache removes the repeats instead. 6,844 non-gating warnings per tidy shard are noted for the owner, untouched.
- **Selecting tests by module in CI**: the gate stays the whole gate (101's devex-ci finding).
- **Retrying a red case green, or raising ctest `-j` past the cores**: never green by retry; more parallelism only after the timing-sensitive cases are fixed, and only measured.
- **`-O1` for ASan**: GCC's `-O2` flow warnings caught a real bug on 12-18; clang-19 is no longer the long pole.
- **A prebuilt container image / a vcpkg prebuild job**: apt costs 10-27 s a leg; a cold vcpkg rebuild happens once per dependency change (nightly 50780579604). Runner minutes, not wall.
- **Heavy TUs** (`app/session.cpp` 64 s debug, `tools/web/look.cpp` 57 s): a product refactor; its own plan after `-ftime-trace` (dev-env DE7).
- **release.yml speed**: not in the required check and shorter than `ci`'s pole.

## PRs

| PR | File | Seats | Ships |
|---|---|---|---|
| 1 | [01-fast-ci-and-dev.md](01-fast-ci-and-dev.md) | 8 | everything above, spec first |

## Preflight

- #140 merged and `main` green; `gh auth status` ok; LLVM 19 local (`clang-tidy-19` present), `/dev/shm` mounted `rw,nosuid,nodev` (exec allowed) here.
- **Baseline first**: one green run of a small code PR and one nightly on `main` after #140 (its leg layout is new: no small-PR run of it exists yet). Their numbers go into `status.yml` `evidence` before any change.

## Risks

- **ASan e2e on Clang only** (D1): a GCC-only memory bug on a path only e2e reaches surfaces at the nightly, not on the PR. Rollback is one line in `ci.yml` LEGS (`--only asan,e2e` on gcc-14).
- **tmpfs** (D5): a runner's `/dev/shm` may be small or `noexec` (fake `gh`/`git` scripts are exec'd from `TMPDIR`): probe both, fall back to disk, say which in the summary line. Durability tests (kill -9) do not depend on the disk: a killed process loses no page cache.
- **Tidy cache** (D4): a missing key input is a false clean. The key's inputs are listed in one function with a test per input (change it → miss). A PR's cache scope cannot reach `main`'s (same model as ccache today).
- **REPL escape wait 300 ms → 2 s** (D9): a started CSI sequence only; a lone Esc keeps the 100 ms. The ui seat checks `docs/idea/` for a stated number first.
- The soak's 90 steps must still fire every rule of the run (a usage limit at call 211: the seat checks the call count, or scales the moduli with the steps).
- `scripts/soak.ts` is perf's file; this plan's e2e seat edits it (one default and its help line) and says so in the PR body.

## Done when

- A small code PR (≤ 5 ccache misses) is green in ≤ 4.5 min wall, median of 3 runs; each leg's `bin/check` ≤ 3.5 min.
- The nightly lints every file without the tidy cache, so a wrong clean in it lives a day at most (17-25 min a leg); a CMake-only PR's tidy legs ≤ 3 min each.
- On an idle 8-core box: `bin/test` ≤ 35 s; `bin/check <one .cpp>` rerun ≤ 20 s; one `.cpp` edit → `lol_tests` relinked ≤ 10 s.
- No gate case over 10 s but the soak; the walk and paste cases 50× green under `ctest -j16` load.
- `docs/idea/12` and `00` § Limits carry the measured numbers (met or not).
