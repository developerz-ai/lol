# 10 — compaction and memory over days (wave C)

Depends on: wave B merged. Steps 3 (ledger lines) and 7 (hand-over per merge) also wait for slice 09's ledger: land steps 1, 2, 4, 5 and 6 first if 09 is not in yet. Owns:
- `src/lol/agent/{compact,loop}.*`
- `src/lol/tools/todo_list.*`
- `src/lol/app/plan_handover.*`
- `prompts/compact.md`
- `tests/agent_compact_*`, `tests/agent_loop_test.cpp`, `tests/tools_todo_*`

## Steps
1. **Compaction never ends a run.**
   - A summary cut at `max_tokens` is retried once, asked to keep each section to N lines and point to `status.yml` and `git log` for the rest (`compact.cpp:316-323`, `loop.cpp:361-364`).
   - If that also fails, elide and pin without a summary.
2. **The prior summary is kept.** Message 0 always survives `fit_input`; the middle is trimmed (`compact.cpp:64-113`). When the history is larger than the compact model's input, summarise in chunks, then summarise the summaries.
3. **Pins.**
   - Add `plan_dir`, re-read at every compaction (`compact.hpp:55`).
   - Add a per-directory diffstat against the start commit ("what is done").
   - Add the PR ledger lines from slice 09.
4. **The todo list stays small.** A finished PR group collapses to one line (`todo_list.cpp:276-299`).
5. **Compaction loop guard.** If the size after compaction is still above 60 % of the threshold, elide harder instead of compacting every turn.
6. **Early, cache-friendly elision.** From 50 % of the window:
   - Reads of a path that a later read supersedes become a stub.
   - Reads made stale by an edit are dropped.
   - Both happen in batches, so the cached prefix stays stable between batches (`compact.cpp:160-229`).
7. **Hand over at every PR merge.**
   - Generalise the hand-over compaction (`plan_handover.cpp:47-50`) to run on each merge in the slice 09 ledger.
   - The merged PR shrinks to its ledger line, and the plan is read again.

## Tests
- `ctest -R 'compact|todo|handover'`. Cases: a cut summary, history at 3× the compact input, and 300 compactions in a loop, where pins and decisions survive and the size stays flat.

## Done when
- The tests above pass.
- This slice's own 300-compaction test passes.
- The overview's wave C integration gate (the soak and the scale e2e) is not this slice's gate.
