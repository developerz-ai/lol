# 021 — `task {id, stop: true}`: main can end one agent

**Context.** Main could start an agent, mail it and wait for it. When one hung (a command that never ends, a model that answers nothing) or worked on something the user had just dropped, the only stop was the user's Esc, which ends every agent. The user of lol has walked away ([00](../idea/00-thesis.md) § Who it's for), so nobody presses it, and the run waited for an agent that could not finish.

**Decision.** `task` takes `stop: true` with an `id`. The agent ends as an Esc would end it: its processes are gone, its report says what it left, its files are free for the next agent, and a follow-up to the same `id` goes on with its context. Main learns that one hangs without looking: mail when a background agent has been at one step for 15 min, and again each time that doubles.

**Why not the alternatives.**
- *A time limit per agent:* a long build and a hung one look the same from outside; main knows which it is.
- *A new tool:* one more schema in every request ([009](009-few-parameterized-tools.md)); a boolean on `task` is enough.
- *lol stops it by itself:* it would throw away work that was only slow.

**Consequences.** `docs/idea/05-subagents.md` and the `task` row of `15-contracts.md` § 3 describe it. The tool block grows by the one field, within its byte budget (`tests/tools_surface_test.cpp`). Workers do not have it: only main starts and stops agents.

2026-12-22
