---
name: root-cause
description: Find and fix the real cause of a failure. Use for "why is X failing", "still not working", a failing run/log/PR URL, a flaky test, any bug.
---
1. Reproduce from the real artifact: the log line, the failing CI job log, the DB row, the actual request. Never hypothesise from names alone.
2. Bisect along the path (input → transform → store → output) to the first wrong value. `git log -S`/`git bisect` when it used to work.
3. Write the chain: symptom → mechanism → cause. If you can't, you haven't found it yet.
4. Write a failing test that captures the cause. Run it; watch it fail for the right reason.
5. Fix the cause. A retry, catch, sleep, timeout bump or special case is not a fix on its own.
6. Add a guard for the whole class (a type, an assertion at the boundary, a lint rule, a test on the contract).
7. Verify against the original artifact: rerun the failing job, replay the request, re-read the row.
Flaky test: run it 20× in a loop to get a rate, find the shared state (time, order, port, DB, randomness), remove it. Never mark it skip/retry.
