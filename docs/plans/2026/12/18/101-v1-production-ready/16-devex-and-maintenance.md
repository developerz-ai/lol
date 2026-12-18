# 16 — dev experience, CI/CD, README, weekly maintenance by dz (wave C)

Depends on: wave B merged (slice 07 owns `scripts/check.ts` and `release.yml` there). Owns:
- `CLAUDE.md`, `README.md`, `.claude/**`, `.dz/**`
- `scripts/**` except `scripts/lib/soak*` (slice 14), `bin/**`
- `.github/workflows/ci.yml`, `.github/workflows/release.yml` (build legs), `ci/build-musl.sh`
- `CMakeLists.txt`, `CMakePresets.json`
- `tests/e2e/user_work_test.cpp`, `evals/judge.py` (the flake only)

The source is an audit of `.claude/`, `CLAUDE.md`, the scripts and the last 200 CI runs, made on 2026-12-18:
- PR runs average 11 min; the gcc-14 leg is the long pole.
- Main runs average 18 min; four tidy legs take about 14 min each.
- ccache hits are 94–100 %.

## Steps

### CI/CD: correct and fast
1. **Public tree on docs-only PRs.** `bin/check-public-tree` runs on every PR, docs-only ones included (`ci.yml:31,44-50`). Today a docs-only PR skips it, which leaves "no private names" unguarded where prose lands.
2. **Main runs tidy on the merge diff** against `HEAD^1`, with a nightly `LOL_TIDY=all` (`scripts/check.ts:121-127`, `ci.yml:62-65`). Main's verdict drops from 18 to about 10 min, and each merge saves about 55 runner-minutes.
3. **Shard the gate's tests.** The gate runs unit tests as Catch2 shards (`--shard-count`) instead of 1,875 ctest processes (`CMakeLists.txt:140-141`). Expected: ASan tests 330 s → about 150 s.
4. **gcc-14 leg.** `--only asan` on gcc-14. The compiler-independent stages run once, on clang-19 (`ci.yml:59-60`).
5. **Slow e2e.** `tests/e2e/user_work_test.cpp:335` drops its 60 s sleep for a fifo.
6. **Eval flake.** `evals/judge.py:617` reaps the process group before temp cleanup. That fixes the flake in run 50155431557.
7. **musl builds.**
   - A cached ccache directory, `--target lol` only.
   - aarch64 builds only on main and tags (`ci/build-musl.sh:10,22`, `release.yml:47-49`).
   - Expected: 7 → 3 min per leg.
8. **CI tool install.** Cache the apt debs or use a prebuilt image, and install only what a leg needs (`ci.yml:94-99`). That removes the 10-minute stalls.
9. **One number.** `12-architecture.md:116` and the build-and-ci agent state one warm-run number, and a check keeps it true.

### Inner loop
10. **`bin/test --changed`** computes its scope before it builds. A prose change builds nothing (`scripts/test.ts:43-61`).
11. **Build only what is graded.** Build `lol_tests` alone when no e2e or bench label is selected (`scripts/test.ts:44`, `check.ts:240`).
12. **Jobs follow the machine.** ctest and tidy jobs default to `nproc`, capped by `LOL_JOBS` (`CMakePresets.json:56`, `bin/tidy:169`).
13. **`-h` everywhere.** `bin/tidy -h` and `bin/dev -h` work. Delete tidy's bash scope branch and the `bin/stop` stub.
14. **A test for CLAUDE.md.** `scripts/lib/claude_md.test.ts`: every `bin/*` is in CLAUDE.md's table and answers `-h` with 0. Add tests for `check.ts` `scoped()/full()` and for `test.ts`.

### `.claude/`, CLAUDE.md, reviewer
15. **CLAUDE.md.**
    - The status line points to § Limits instead of keeping its own list. Drop "ask not built", "from M1", "M0 has none" and the `--match-head-commit` advice (`CLAUDE.md:5,20,67,69`).
    - Add `bench` to the gate stages and `python3` to the toolchain.
16. **Agents.**
    - New `app-wiring` and `config-and-proc` agents. `perf` owns `simd/`, `bench/` and soak.
    - Every agent says the same thing: `bin/test --changed`, then `bin/check <paths>`, never the full gate.
    - One owner for `site/**`.
    - Remove the stale facts (CLI11, "provider planned") and cut the boilerplate.
17. **Commands.** In `.claude/commands/feature.md`, use `bin/test -L <module>` and `bin/check <paths>` instead of per-test targets, and list the gate stages from `bin/check -h`.
18. **Skills.**
    - New `evals-and-ab`: dry runs are free, paid runs are capped, results go under `evals/results/`.
    - New `perf-budgets`: `bench/run.sh`, `bin/soak`, `bin/mem`.
    - Fix `memory-debugging` (`bench/run.sh`, `bin/mem`), `release` (rc tags, the old-update job, `ci/check-version.sh`) and `add-tool` (forge/mcp/web, the tool inventory, the guide).
    - Remove the "deleted once v0.1.0 ships" promises.
19. **One dependency rule.** `.dz/maintainer/reviewer.md`, `skills/new-module` and `docs/standards/README.md` cite the rule in `12-architecture.md` instead of copying it.
20. **Permissions.** Commit `.claude/settings.json` with an allowlist of `bin/*`, `gh run|pr view|list` and `ctest`.
21. **Version.** `CMakeLists.txt:5` and `vcpkg.json` come from the last tag, so dev builds stop calling themselves `0.1.0-dev`.

### README
22. **A README that sells it in one screen.**
    - A real recorded run (asciinema or an SVG cast from `--json`).
    - The range, one ask from a 100-line fix to a program of many large PRs.
    - Install in two lines.
    - The five commands.
    - The M7 numbers against Claude Code, once slice 15 lands.
    - The v1 promise.
    
    No claim without evidence.

### Weekly maintenance by developerz.ai
23. **`schedules:` in `.dz/maintainer/maintainer.yml`, each with a brief in `.dz/briefs/`:**
    - **`improve`**, weekly on Monday:
      - Read the signals: main CI, nightly tidy, bench trend, soak, open issues.
      - Pick at most 3 improvements: a break, then dependency drift (vcpkg baseline, toolchain), then speed with numbers, then a gap in § Limits.
      - Each ships through `bin/pr-merge`.
    - **`spec-drift`**, weekly: reads `docs/idea/` against `src/lol/` the way this plan's audits did, and files one PR per area.
    - **`release-due`**, weekly: judges whether main has user-visible changes since the last tag, and if so tags a patch or minor through the `release` skill. `release.manager` stays `none`; the brief does the release.
    - **`evals-dry`**, weekly: `evals/run.sh` dry run and the judge suite. A paid run happens only within a monthly cap written in the brief.
    
    Every brief states what it may change, its spend cap, and what it reports.
24. **Policy.** `pr.required_checks` names the real check names after the CI split. Keep the non-goals; add "a fake green: a skipped or loosened gate".

## Tests
- `bun test scripts`, `bin/check .claude CLAUDE.md scripts`, and `actionlint` on the workflows.

## Done when
- The PR CI long pole is ≤ 7 min warm and main's verdict ≤ 10 min, both measured over 10 runs.
- The new `claude_md` test passes.
- The first scheduled `improve` run opens a PR that merges green.
