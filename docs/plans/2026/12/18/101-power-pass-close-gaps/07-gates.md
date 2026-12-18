# 07 — gates: dependency rule, bench, release

Depends on: 01 (the rule as written in `12-architecture.md`). Owns:
- `scripts/lib/deps.ts` (new), its test, `scripts/check.ts`
- `bench/**`
- `.github/workflows/release.yml`
- `tests/tools_surface_test.cpp`

## Steps
1. **`deps.ts`.**
   - Parse `#include "lol/<module>/…"` across `src/lol/`. Fail on any edge the rule in `12-architecture.md` does not allow.
   - Run it in the `scripts` stage of `bin/check` (`scripts/check.ts:197-205`).
   - Failure-first test: a fixture tree with `ui → agent` fails.
2. **Bench on the shipped binary.**
   - `bench/run.sh` grades the musl artifact (`ci/build-musl.sh`) when one is present.
   - A glibc build reports `binary_mb` as "glibc, not graded" (`bench/lib.sh:22-26`).
   - Re-baseline from the musl binary.
3. **Regression check always runs.** `bench/harness.cpp:1751-1756` runs the 20 % regression check even for a metric over its budget, and reports both.
4. **Bench in release.** The `verify` job in `release.yml` (`:249-291`) runs `bench/run.sh` on the musl binary. A metric over budget fails the release, unless § Limits names it with a number. That makes `16:19` true.
5. **Tool budget.** `tests/tools_surface_test.cpp` measures the whole tool block, `task`, `send`, `done_when`, `set_models` and `ask` included (spec `15:135`).

## Tests
- `bun test scripts/lib/deps.test.ts`, `bench/selftest`, `ctest -R tools_surface`.

## Done when
- `heavy bin/check` exits 0. `bin/ci --list` legs pass.
- A dry run of release `verify` (`bin/ci release-verify`, or `act` if no such leg exists) grades the musl binary.
