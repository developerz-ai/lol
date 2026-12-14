---
name: memory-debugging
description: "Use for a leak, crash, segfault, data race, UB, sanitizer report, high RSS or a bench memory regression in lol."
---

# Memory and sanitizer debugging

| Problem | Tool | Command |
|---|---|---|
| use-after-free, overflow, leak, UB | ASan + UBSan + LSan | `heavy cmake --build --preset asan && ctest --preset asan -R <test>` |
| data race, coroutine/strand misuse | TSan | `heavy cmake --preset tsan && heavy cmake --build --preset tsan && ctest --preset tsan -L concurrency` |
| leak or growth in a long run | heaptrack | `heaptrack -o tmp/lol/ht build/debug/lol …` then `heaptrack_print tmp/lol/ht.*.zst \| head -60` |
| peak heap | massif | `valgrind --tool=massif --massif-out-file=tmp/lol/massif.out build/debug/lol …` then `ms_print` |
| uninitialised reads (no sanitizer build) | memcheck | `valgrind --leak-check=full --error-exitcode=1 build/debug/lol -v` |
| RSS budget | bench | `heavy bench/run` (budgets: `docs/idea/12-architecture.md`) |

## Rules
1. Reproduce with a test first; it must fail under the sanitizer before the fix.
2. The fix is ownership (RAII, an arena, `unique_ptr` with a deleter), never a manual free in business code.
3. A `string_view` or `span` must not outlive its arena turn. Look there first for a heap-use-after-free in the agent or provider.
4. Reports go to `tmp/lol/`, never into the tree. Suppressions only for third-party false positives, with the upstream issue named.
