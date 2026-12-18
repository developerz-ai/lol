# 14 — startup context, long-run ops, soak (wave C)

Depends on: wave B merged. Owns:
- `src/lol/agent/context.*`
- `src/lol/store/**` except `heavy.*`
- `src/lol/app/headless.*`
- `tests/e2e/soak_test.cpp`, `tests/e2e/scale_test.cpp` (new; the wave C integration gate, after slices 09–13), `scripts/lib/soak*`, `tests/store_*`, `tests/agent_context_*`

## Steps
1. **Startup tree.** The tree comes from `git ls-tree`, honours ignore rules, and lists every top-level name before sharing the rest round-robin (`context.cpp:80-113`).
2. **Retention never prunes unfinished work.** An unfinished judged run younger than 14 days is kept; the cap applies only to finished sessions (`sessions.hpp:21`).
3. **Transcript archive.** The sessions rewrite appends compacted-away messages to a `messages_archive` table, with a cap per session (`session.cpp:2371` stays unchanged, because the store does it).
4. **Maintenance on a timer.**
   - Maintenance runs on a 24 h in-process timer.
   - A scratch spill that a live session still references is exempt from the 7-day sweep (`store/maintenance.cpp:207`).
5. **Watchdog.**
   - Track spend and wall time per closed done-when item. Escalate on the ladder when far above the run's median.
   - `-p` resumes itself on a failed (not deferred) exit, up to 3 times. That is default behaviour, not a flag (simple but powerful).
6. **Soak.** `bin/soak` adds hive steps (`task` calls), 50 compactions and 10 PRs. RSS and fds must stay flat.

## Tests
- `ctest -R 'store|context|soak'`.

## Done when
- The tests above pass.
- A `bin/soak --steps 2000` run with the hive is flat on RSS and fds, and its numbers are in the PR body.
