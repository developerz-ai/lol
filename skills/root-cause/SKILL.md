---
name: root-cause
description: Find and fix the real cause of a failure. Use for "why is X failing", "still not working", one that came back, a flaky test, a log whose cause the first read does not show.
---
1. Reproduce from the real artifact: the log line, the failing CI job log, the DB row, the actual request. Never hypothesise from names or a fixture alone.
2. Bisect along the path (input → transform → store → output) to the first wrong value. `git log -S` or `git bisect` when it used to work.
3. Write the chain symptom → mechanism → cause. Can't write it: you haven't found it yet. Asked only why → that chain is the answer: change nothing.
4. A failing test that captures the cause, seen failing for the right reason; then the fix of the cause.
5. A guard for the whole class (a type, an assertion at the boundary, a lint rule, a test on the contract), so the next instance fails at once.
6. Verify against the original artifact: rerun the failing job, replay the request, re-read the row.
Flaky test: loop what goes red, the whole suite or job (a worker: its own files' tests), not only the test you suspect, to get a rate; find the shared state (time, order, port, DB, randomness), remove it. Never mark it skip or retry: that hides the next real failure too.
