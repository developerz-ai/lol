# 01 — PR 1: fast CI and dev loop

> Part of [overview.md](overview.md). Depends on: #140 merged. 8 seats, one PR, one branch, one checkout.

**Aim:** a small code PR is green in ≤ 4.5 min, the inner loop in ≤ 35 s, and no test waits on a clock, a disk flush or luck. Decisions D1-D9 in the overview are settled; the seats carry them out.

## Strategy

- **Baseline, change, measure.** Every seat writes its before number (from the findings, or re-measured on the same box) in its first commit message and its after number in the PR body. A lever that measures under half its estimate is reverted and listed in `status.yml` `tried_failed`.
- **Spec first:** the docs seat changes `docs/idea/12` (D1's stage, D4, D5, D6, D7) before the gate seat's code lands in the branch.
- **A fake proves the same branch, never less.** Each test changed keeps a line saying what it proves (tests.md § 1, last column). A fake that makes a case pass without reaching the code under test is a red review.
- **Parameters, not interfaces.** A wait becomes an option with today's value as its default (`WalkOptions::ahead`, a busy timeout in `Db`'s open options, the hub's waits in its deps, a clock for `Job` silence): production behaviour does not change.
- **Order inside the PR:** wave 1 everything independent; the gate seat lands the stage split and `TMPDIR` before wave 2 measures; wave 3 is the CI runs.
- Careful: `ci.yml` LEGS lines are read by `scripts/lib/workflow.ts` and asserted by `scripts/ci-parity.test.ts`; the tidy cache must never store a red or partial result; tmpfs must be probed for exec, not assumed.

## Waves

| Wave | Seats | Ends with |
|---|---|---|
| 1 | docs, tidy, cmake, tools, store, app, e2e | each seat's `bin/check <its paths>` exit 79 |
| 2 | gate (stage split, LEGS, TMPDIR, ordering, eval harness), then every seat re-measures | `heavy bin/check` green; `bin/ci gcc-14`, `bin/ci clang-19`, `bin/ci tsan` green |
| 3 | gate | 3 CI runs, numbers in `status.yml` and `docs/idea/00` § Limits |

## Seats

| Seat | Owns (exclusive) | Findings | Strategy | Model |
|---|---|---|---|---|
| docs (build-and-ci) | `docs/idea/12-architecture.md`, `docs/idea/00-thesis.md`, `.claude/skills/fakes-and-fixtures/SKILL.md`, `.claude/skills/verify-change/SKILL.md` | ci CI1-CI4, dev-env DE1-DE5 | Spec first: § CI the `e2e` stage and the leg table of D1, the tidy cache and its key (D4), tmpfs `TMPDIR` (D5), the thin archive (D6); § Limits the measured numbers at the end. The fakes skill names the new seams (sync fn, walk ahead, busy timeout, hub waits, silence clock) and "tmpfs is the default TMPDIR of a test run" | cheap |
| gate (build-and-ci) | `scripts/check.ts`, `scripts/check.test.ts`, `scripts/test.ts`, `scripts/test.test.ts`, `scripts/lib/ctest.ts`, `scripts/lib/ctest.test.ts`, `scripts/lib/shards.ts`, `scripts/lib/shards.test.ts`, `scripts/shard-run.ts`, `scripts/ci-scope.ts`, `scripts/ci-scope.test.ts`, `scripts/lib/ci-scope.ts`, `scripts/lib/ci-scope.test.ts`, `scripts/ci.ts`, `scripts/ci.test.ts`, `scripts/lib/workflow.ts`, `scripts/lib/workflow.test.ts`, `scripts/workflows.test.ts`, `scripts/ci-parity.test.ts`, `.github/workflows/ci.yml` | ci CI1-CI3, CI7, CI8; dev-env DE4 | D1: stage `e2e` (asan build, `-L e2e`), `TSAN_LABELS` without `soak`, LEGS per the overview, the nightly-only `gcc-14-e2e` leg via `ci-scope`. D5: one function makes the per-run tmpfs dir (probe write + exec, fallback, RAII removal), used by `bin/test` and `bin/check`. CI3: long cases start first (with the cmake seat's `COST`, or the shard runner orders `[slow]` first; no hand list of names). CI7: eval harness per file, 4 at a time. `actions/cache` steps for `~/.cache/lol-tidy` as the tidy seat specifies. Try `LOL_TEST_SHARDS` in `bin/test`: keep only if ≥ 20 % faster, 3 runs | strong |
| tidy (build-and-ci) | `bin/tidy`, `scripts/tidy.ts` (new), `scripts/tidy.test.ts` (new), `scripts/lib/tidy-cache.ts` (new), `scripts/lib/tidy-cache.test.ts` (new), `scripts/lib/scope.ts`, `scripts/lib/scope.test.ts`, `scripts/doctor.ts`, `scripts/doctor.test.ts` | ci CI4, CI5, CI10; dev-env DE2, DE6 | Move `bin/tidy`'s logic to Bun (decision 008; the third-party filter and its self-test move with it, same behaviour). D4: the key function with one test per input (a removed `NOLINT` comment must change the key); store only clean results; print "N cached, M tidied". CI5: `shardOf` by stable hash. Doctor: prune `~/.cache/lol-tidy` by age with `--prune`; note a full ccache (DE6). Mail the gate seat the cache path and key prefix | strong |
| cmake (build-and-ci) | `CMakeLists.txt`, `cmake/**`, `CMakePresets.json`, `.clangd` (new) | ci CI3, CI6; dev-env DE1, DE3, DE5 | D6 thin archive in Debug only (measure the edit loop before/after). D7: the SIMD kernels as an object library both `lol_core` and `lol_bench_kernels` use; `bench_kernels_summary` labels `bench;slow`. CI3: if `COST` is the route, a `cmake/` helper that sets it for `[slow]`-tagged cases after discovery (the e2e seat calls it in `tests/e2e/CMakeLists.txt`). `.clangd` → `build/debug` | cheap |
| tools (tools-and-processes) | `src/lol/tools/walk.hpp`, `src/lol/tools/walk.cpp`, `src/lol/tools/fs.hpp`, `src/lol/tools/fs.cpp`, `src/lol/tools/tasks.hpp`, `src/lol/tools/tasks.cpp`, `src/lol/tools/process.cpp`, `tests/tools_walk_test.cpp`, `tests/tools_write_test.cpp`, `tests/tools_edit_test.cpp`, `tests/tools_bash_test.cpp`, `tests/tools_process_test.cpp`, `tests/tools_grep_test.cpp`, `tests/support/**` | tests § 1 rows 1-3, 7-8, 14; § 3a | Walk flake first (D9: `ahead` option, latch, derived bound, 4k-file tree; the 120k case stays `[slow]`). `sync_dir` takes its sync function. `Job` silence reads an injected clock. Bash cases sleep only where they prove process hygiene. The fakes go in `tests/support/`; other seats ask here by mail | strong |
| store (store-sqlite) | `src/lol/store/db.hpp`, `src/lol/store/db.cpp`, `tests/store_db_test.cpp`, `tests/store_heavy_test.cpp`, `tests/store_stress_test.cpp`, `tests/app_tool_services_test.cpp` | tests § 1 rows 10-11; § 2 db.cpp row | Busy timeout as an open option (default 5 s); the three busy cases use 100 ms and still prove "a wait, not a failure" and "named, says to wait". Stress stays, measured on tmpfs | cheap |
| app (app-wiring) | `src/lol/app/model_hub.hpp`, `src/lol/app/model_hub.cpp`, `tests/app_model_hub_test.cpp`, `tests/config_keys_test.cpp`, `tests/agent_subagents_test.cpp` | tests § 1 rows 9, 12, 13 | The hub's 5 s / 2 s waits come from its deps (it already takes a `provider::Clock`); keys: 300 ms deadline, the pid file still proves the group died; "Esc during a spawn" (10 s): find the real waits left and put them on the fake executor | strong |
| e2e (app-wiring) | `tests/e2e/**`, `src/lol/ui/repl.cpp`, `scripts/soak.ts`, `scripts/soak.test.ts` | tests § 1 rows 4-6, 15-19 (of "The rows worth acting on"); § 3b; § 4 | D2: soak 90 steps in the gate (check every rule still fires), `bin/soak`'s help says so; one ctest entry per replay; scale ÷5 with its window. D9 paste: `ic_set_tty_esc_delay(100, 2000)`, "lol read it" (pty input drained) instead of the 60 ms sleeps. `stays_quiet` 700 ms ×11 and 500 ms waits: replace only by an event that exists. Then profile one median case's fixed cost (1 s, mostly sys: tests § 6) and cut what it shows (fixture repo by copy, not 7 git runs) | strong |

## Gate

- Per seat: `bin/test -L <module>` then `bin/check <its paths>` (79).
- Wave 2: `heavy bin/check`; `bin/ci gcc-14`, `bin/ci clang-19`, `bin/ci tsan`, `bin/ci tidy-1`.
- Flakes: the walk and paste cases with `ctest --repeat until-fail:50` while a second `ctest -j16` runs the fast tier.
- CI: 3 runs of the PR head (rerun with `gh run rerun`), each leg's stage times copied into `status.yml` `evidence`.

## Done when

The overview's "Done when", plus: every changed test states what it proves; `bin/check -h`, `bin/test -h` and `bin/tidy -h` describe the new behaviour; `scripts/ci-parity.test.ts` passes with the new LEGS; nothing left in `/dev/shm` after a run, red or green.
