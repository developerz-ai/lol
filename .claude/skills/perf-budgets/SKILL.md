---
name: perf-budgets
description: "Use when a change may move startup, first token, binary size, RSS or a SIMD kernel, or when bench or the soak is red: what to measure with, before and after."
---

# Performance budgets

The budgets are the spec's (`docs/idea/12-architecture.md` § Memory and speed), as data in `bench/budgets.json`; `bench/baseline.json` is the last recorded run.

| Question | Command | Notes |
|---|---|---|
| every budget, against the baseline | `heavy bench/run.sh` | grades `build/dist-linux/lol` (the static musl build of `ci/build-musl.sh`, what ships) when it exists, else builds the release preset and reports its glibc size without grading it; fails on a budget missed, a missing baseline or a regression over 20 % (checked for a metric over budget too; a timing only against a baseline of the same machine) |
| what a release grades | `bin/ci release-bench` | budgets only, on the musl binary: release.yml's `bench` job, before publishing |
| quick look | `heavy bench/run.sh --fast` | fewer samples |
| record a new baseline | `heavy bench/run.sh --record` | only in a PR that explains the delta |
| the bench tooling itself | `bench/selftest` | in the gate's `bench` stage |
| SIMD kernels | the `Kernel bench` step of CI, or `bench/run.sh` | each kernel against its scalar reference (`bench/kernels.json`) |
| flat over a long run | `bin/soak [--steps N] [--preset release]` | RSS, fds and lol.db must stop growing |
| where the memory goes | `bin/mem heaptrack [test spec]` or `bin/mem heaptrack --lol <args>` | data files under `tmp/lol/` |

## Rules
1. **Measure first.** No optimisation without a number that shows the problem, and none merged without the number that shows the gain. Both go in the PR.
2. Timings only on a quiet box: everything here runs under `heavy`.
3. A metric over budget is red, unless `docs/idea/00-thesis.md` § Limits names it with its number. Changing a budget is a spec change: the doc and `bench/budgets.json` in the same PR.
4. The glibc dev build's size is not the shipped size; grade size on the musl binary.
5. `startup_rss_mb` (peak RSS of `lol -v`) is reported without a budget: a jump in it is a new static or start-up allocation cost. Explain one in the PR.

## Memory discipline (what review checks)
- **Stack first.** Small fixed-size data on the stack or inline (`std::array`, small-buffer types); `std::string_view` and `std::span` parameters, never `const std::string&` where a view does.
- **No heap per item on a hot path.** `reserve()` from known sizes, reused buffers, moves; per-turn work in the turn arena (`std::pmr`, Boost.JSON monotonic resource); `unique_ptr` or a value before `shared_ptr`.
- **Layout.** Contiguous vectors of structs or flat maps on hot paths; `std::map`/`std::list` only for ordering or iterator stability.
- **Big data never enters the heap whole.** mmap views, streaming, rings and LRUs with a cap and a count of what was dropped; peak RSS stays flat (`stream_rss_mb`, `bin/soak`).
- **One owner per resource**; no view outlives its owner (a `string_view` into a vector that grows, a lambda holding a reference to a temporary).
- **Prove it:** a hot-path change carries a bench number before and after, or `bin/mem heaptrack` allocation counts; ASan and LSan stay clean.
