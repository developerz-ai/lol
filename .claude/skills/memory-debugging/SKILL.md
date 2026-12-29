---
name: memory-debugging
description: "Use for a leak, crash, segfault, data race, UB, sanitizer report, high RSS or a bench memory regression in lol."
---

# Memory and sanitizer debugging

| Problem | Tool | Command |
|---|---|---|
| use-after-free, overflow, leak, UB | ASan + UBSan + LSan | `cmake --preset asan && heavy cmake --build --preset asan --target lol_tests && ctest --preset asan -R <test>` |
| data race, coroutine/strand misuse | TSan | `cmake --preset tsan && heavy cmake --build --preset tsan --target lol_tests && ctest --preset tsan -L concurrency` |
| uninitialised reads, leaks without a sanitizer build | memcheck | `bin/mem valgrind [catch2 test spec]` or `bin/mem valgrind --lol <args>` |
| leak or growth, who allocates | heaptrack | `bin/mem heaptrack [catch2 test spec]`; it prints the summary and the data file under `tmp/lol/` |
| growth over a long run | soak | `bin/soak --steps 3000`: RSS, fds and lol.db must stop growing |
| RSS budget | bench | `heavy bench/run.sh` (budgets: `bench/budgets.json`, the `perf-budgets` skill) |

Before running the direct CMake recipes above, run `source bin/lib.sh` once from the repo root in Bash to export the same `VCPKG_ROOT` that `bin/setup` uses. The `bin/` scripts resolve it themselves.

On Linux, `FATAL: ThreadSanitizer: unexpected memory mapping` during discovery means the runtime could not initialize. Use a dedicated runner with CI's `vm.mmap_rnd_bits=28` setting or a verified compatible runtime. Do not change a shared host or suppress the failure.

## Rules
1. Reproduce with a test first; it must fail under the sanitizer before the fix.
2. The fix is ownership (RAII, an arena, `unique_ptr` with a deleter), never a manual free in business code.
3. A `string_view` or `span` must not outlive its turn's arena: look there first for a heap-use-after-free in the agent or the provider.
4. Reports go to `tmp/lol/`, never into the tree. Suppressions only for third-party false positives, with the upstream issue named.
5. Fix the class, not the instance: after the bug, check the code around it against the memory discipline in the `perf-budgets` skill (stack first, no heap per item on a hot path, flat layouts, big data never whole in the heap, one owner, no view outliving its owner).
6. An RSS or allocation regression is proved fixed by a number: `bin/mem heaptrack` allocation counts, or the bench metric (`idle_rss_mb`, `stream_rss_mb`, `startup_rss_mb`) before and after, in the PR.

## A data race or a hang
- Reproduce it in a `[concurrency]` test that touches the shared state from real threads. The gate's tsan stage runs every such test, one ctest process per case, never sharded. Use fake clocks, never sleeps.
- The fix is less sharing:
  - First choice: a strand, message passing, or a value moved across.
  - Otherwise: one mutex per invariant, held narrowly, never across I/O, a callback or a model call, with a fixed order when two locks nest.
  - Atomics only for single flags and counters.
- A hang at exit means a job that ignores its `stop_token` or cancellation slot, or a join that waits out a child. Interrupt it (`sqlite3_interrupt`, kill the process group); never lengthen a timeout.
- No new threads. Use the io_context, strands and the blocking pool (`docs/idea/12-architecture.md`). A long-lived thread that must exist is a `std::jthread` with a `stop_token`, owned by an object.
