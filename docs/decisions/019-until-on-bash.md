# 019 — `until` on `bash`: a command that says it is ready wakes the agent

**Context.** An agent starts a server, a watcher or a long build and needs to know when it is ready, not when it ends. `bash` had two ways: run it in the foreground (blocks until it exits, or 10 min) or `background: true` (a reminder when it exits). Neither fits "the server is listening": the model wrote `sleep 5; curl …` or a bounded poll loop, which the hygiene guard refuses ([09](../idea/09-hygiene.md) § Guards), and the prompt promised a wake-up on output that nothing delivered (findings TS10, 2026-12-20). A wait tool would be one more tool and one more verb ([009](009-few-parameterized-tools.md)).

**Decision.**
- `bash` gets one optional param, `until: string`, a regex (Boost.Regex, Perl syntax, checked by the same guard as `grep`'s: no nested repeats). It is matched against each output line after cleaning (ANSI stripped, `\r` redraws collapsed), the line the model would see. A line over 64 KiB is never matched: it is not held whole, and a piece of it would fake a line start or end to `^`, `$`, `\A`, `\z` (a ready line is short).
- **Foreground:** the call returns at the first line that matches, with the output so far and `matched: <line>`; the command keeps running as a background task (its id in the result, the usual reminder when it exits). A command that exits first returns as today, with `until never matched`.
- **Background:** the start returns as today; the first match pushes a reminder `task <id> matched: <line>`, so the agent wakes on readiness. The exit reminder still follows.
- A background task has no silence kill unless `silence_ms` is given (TS4): a quiet server is fine. `until` does not change that.
- Matching stops after the first match: one wake-up per call.

**Why not the alternatives.**
- *A `wait` tool:* one more tool in every request's tool block, and a second call per readiness check; a param costs about 160 bytes of schema.
- *Wake on any output:* a chatty server wakes the agent on every request it logs.
- *`curl --retry`:* still taught in the refusal for HTTP servers, and it runs today; `until` covers what has no port (a watcher's "compiled", a test runner's "Listening").

**Consequences.**
- `docs/idea/15-contracts.md` § 3 `bash` row gains `until?: string`; the tool block budget in `tests/tools_surface_test.cpp` grows with it.
- `prompts/system.md`'s wake-up promise becomes true; the guard's poll refusal names `until`.
- A regex that never matches costs nothing: the command runs as it would have, and the result says it never matched.

2026-12-20
