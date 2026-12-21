# Findings: where CI's time goes (measured 2026-12-21)

Sources: run 50816175140 (PR #140 head `435997d`, 19.5 min wall), its job logs; earlier green runs 50536615588, 50523472923 (code PRs), 50659384482 (push to main), 50590754424 (docs PR), 50780579604 (nightly). Step times from `gh run view --json jobs`; stage times from each leg's `bin/check: green in …` line, which prints every stage. Runner: ubuntu-24.04, 4 vCPU. Raw logs: `tmp/lol/plan-fast-ci/raw/` (not landed).

## Leg by leg, run 50816175140 (the 19.5 min run)

| Leg | Job | Setup before `bin/check` | `bin/check` stages | Notes |
|---|---|---|---|---|
| tidy-1 | 1150 s | 31 s (apt clang-19 + clang-tidy 17 s, caches 6 s, setup 6 s) | configure 5, **clang-tidy 1116 s, 107 files** | scope = all: #140 touched CMake (`scripts/lib/scope.ts:47`) |
| tidy-2/3/4 | 909 / 1036 / 960 s | 25-31 s | clang-tidy 877 / 1004 / 910 s, 107 files each | |
| gcc-14 | 989 s | 36 s | configure 6, **build 593 s** (ccache 374/438, 85 %), unit 122 s (12 shards), **other 219 s** | |
| clang-19 | 643 s | 44 s | format 9, configure 6, build 349 s (85 %), unit 98 s, other 126 s | |
| tsan | 382 s | 60 s (apt 27 s) | configure 3, build 191 s (85 %), tests 115 s | |
| bench | 244 s | 21 s | bench selftest 38, eval harness 78, then **kernel bench step 96 s** (a release LTO build of all 204 `lol_core` objects, then the run) | |
| lint | 18 s | | public tree + scripts 11 s | |

## A typical code PR (warm ccache): tests are the cost, not the build

| Run | gcc-14 `bin/check` | clang-19 | tsan |
|---|---|---|---|
| 50536615588 | 238 s: build 34 (99 %), unit 56, **other 140** | 281 s (bench was still in this leg: 105 s) | 143 s: tests 131 |
| 50523472923 | 313 s: build 14 (100 %), unit 99, **other 190** | 351 s | 152 s: tests 142 |
| 50659384482 (main) | 277 s: build 26, unit 85, **other 157** | 310 s | 119 s: tests 112 |
| 50590754424 | 321 s: build 24, unit 96, **other 190** | 362 s | 147 s: tests 137 |

Whole-run wall of green code PRs before #140: 399, 408, 445, 443, 471, 511 s (median 444 s = 7.4 min). #140 moved bench, format and scripts out of clang-19, so **gcc-14 is now the long pole**: ~37 s setup + ~300 s of `bin/check`, of which unit + e2e are 240-290 s.

| ID | Where | Problem → hint | Number |
|---|---|---|---|
| CI1 P1 | `scripts/check.ts` asan stage; `ci.yml` LEGS | The whole e2e suite runs under ASan **twice** (gcc-14 and clang-19) and a third time under TSan. gcc's ASan is 1.75× slower on it: 289 e2e cases sum 815 s (gcc) vs 464 s (clang) vs 344 s (tsan) → `e2e` its own stage; ASan e2e on clang only (TSan keeps e2e); gcc-14 grades build, warnings, unit, canaries | gcc-14 "other" 140-219 s → ~15 s (canaries, corpora, `lol -v`, the kernel summary) |
| CI2 P1 | `scripts/check.ts:84` `TSAN_LABELS` | The `[soak]` case runs in the asan stage and again under TSan: 65 s gcc, 48 s clang, 37 s TSan → out of TSan (the 4-worker soak `soak_test.cpp:643`, 4.2 s, stays) | −37 s TSan |
| CI3 P1 | ctest scheduling | No cost data on a runner and a broken one locally ([tests.md](tests.md) § 6): long cases start by number. The soak (#2494 of 311) started ~193rd and ended the step → `COST` on long cases | the 4 longest e2e: 48+11+10+10 s clang |
| CI4 P1 | `bin/tidy` (bash) | clang-tidy costs **48.9 s for `src/lol/store/kv.cpp`** whose compile is 5.4 s (9×); 237 checks walk a 108k-line TU, the slowest check 2.9 s (`misc-const-correctness`): no single check to blame. Nothing caches a clean result: the nightly and every CMake/preset/port change re-tidy all 428 `.cpp` (907-1363 s per leg) → a result cache keyed on the preprocessed TU (0.5-2.2 s to make: kv 0.52, session 1.55, tools_look_test 2.21 s), the raw bytes of the source and its project headers (a `NOLINT` is a comment, which preprocessing strips), the full command, every `.clang-tidy`, `clang-tidy --version` and the filter's own source; only a clean result is stored | tidy legs 909-1150 s → est. ≤ 120 s when the TUs did not change |
| CI5 P2 | `scripts/lib/scope.ts:62` `shardOf` | Shards are `index % n` of the sorted list: one added file moves ~all files to another shard, so a per-shard cache would miss → shard by a stable hash of the path | |
| CI6 P2 | `CMakeLists.txt:151-152` | `lol_bench_kernels` links all of `lol_core`, so the bench leg builds 204 release LTO objects for one SIMD bench: 72 s of the 96 s step → link only the SIMD kernels (an object library `lol_core` also uses) | bench leg 244 → ~170 s |
| CI7 P2 | `scripts/check.ts:291-295` | The eval harness (`python3 -m unittest discover -s evals/tests`) runs in one process: 72-85 s → one process per test file, 4 at a time (prior estimate 77 → ~25 s, `docs/plans/2026/12/20/101-v1-1-rock-solid/findings/devex-ci.md` § Speed levers) | bench leg → ~120 s |
| CI8 P2 | asan stage, unit shards | 12 Catch2 shards on 4 cores: 44-122 s. The long poles are the disk/sleep cases of [tests.md](tests.md) § 1 (codemod, walk 120k, write sync, stress, busy timeouts) | est. → 40-70 s |
| CI9 P3 | nightly 50780579604 | `vcpkg-clang-19-*` restored from an old key, "Restored 0 package(s)": every leg rebuilt all 71 packages (configure 275-393 s) on the night after the baseline/compiler changed. Runner minutes only, once per dependency change → **not acted on** | |
| CI10 P3 | tidy legs' logs | 6,844 non-gating warnings in tidy-1's log alone (5,307 `readability-redundant-member-init`). Not a speed problem; loosening a check is not allowed → **not acted on**; noted for the owner | |

## What the run spends before any work

Checkout 1-2 s, bun 1-7 s, apt 10-27 s, cache restores 10-20 s (vcpkg clone 283 MB, packages 41-49 MB, ccache 120-302 MB), `bin/setup` 5-12 s. ~35-60 s per leg. A prebuilt container image would trade apt for an image pull of similar cost: **not acted on**.

## release.yml

5.9-7.3 min on a PR, beside `ci` (the musl build 276 s, budgets 45 s). Not in the required `check`, and shorter than `ci`'s pole: **not in this plan** (release-and-update's area).
