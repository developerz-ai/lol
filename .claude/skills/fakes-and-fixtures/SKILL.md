---
name: fakes-and-fixtures
description: "Use when writing a test that needs a provider, network, process, clock, filesystem or terminal: use or add a fake in tests/support, never the real thing."
---

# Fakes and fixtures

| Need | Use | Never |
|---|---|---|
| a model | `FakeProvider` (`tests/support/agent_fakes.hpp`) for the loop, `FakeTransport` (`provider_fakes.hpp`) or a local SSE server replaying `tests/fixtures/sse/<provider>/` for the wire | a live API, a key |
| HTTP | a Beast server on `127.0.0.1:0` | a public URL |
| processes | `FakeShell` (`agent_fakes.hpp`), `FakeRunner` (`config_fakes.hpp`), `FakeGhRunner` (`tools_forge_fakes.hpp`) | the real shell, except in `tools_*` tests that prove process hygiene |
| time | `FakeClock` (one each in `provider_fakes.hpp`, `store_fakes.hpp`, `ui_fakes.hpp`), `FakeSteadyClock` for silence (below) | `sleep` in a test |
| files | a temp dir owned by the test (removed in its destructor), under `TMPDIR`: on tmpfs in `bin/test`, `bin/check` and CI, on the disk when you run `lol_tests` by hand | the repo tree or the real `$HOME`, a path under `/tmp` written out |
| terminal | `VtSink` (`ui_fakes.hpp`): it plays the bytes into a screen | stdout |

## A test never waits out a limit
A timeout, a silence window, a busy wait, a flush: production passes the real value as a default, the test passes a small one or a fake, and proves the same branch was taken. The seams that exist:

| Wait | Seam | In a test |
|---|---|---|
| a silent command or job | `BashOptions::clock`, `JobSpec::clock` | `FakeSteadyClock` (`tools_small_fakes.hpp`): stands still until `advance()` |
| the flush of a whole file system | last parameter of `tools::write_atomic` | `std::ref` of a `FakeSyncFs` (same header): records what was flushed; `error` makes it fail |
| a lock another process holds on `lol.db` | `busy_wait` of `store::Db::open` | 100 ms; the case still proves a wait, not a failure |
| a model list that never comes | `HubDeps::list_wait` of the model hub | a few ms |
| walk helpers listing far ahead of a slow callback | `WalkOptions::ahead`, counted by `held_back` | a small `ahead` and a small tree |
| a command that must go on only when the test says so | none needed: it reads a fifo | `TalkPipe` (`tools_fakes.hpp`): `read -r _ < '<path>'` in the script, `say("\n")` in the test |
| another thread's work | none needed | `poll_until()` (same header) on the state itself, never a fixed sleep |

A case that stays long because its input is big is tagged `[slow]`: the inner loop leaves it out, and the gate starts it first. A random walk has two cases: a few seeds in a few seconds, and the long form tagged `[slow][nightly]`, which only CI's nightly and a run by hand take (`bin/test -L nightly`). What failed once becomes a fixed case: its input, not its seed, which means something else once the generator changes. One dice roll per statement, or GCC and Clang build different inputs from one seed. At most 60 s each under ASan.

## Rules
1. A double goes behind the smallest interface the code already has. Do not add an interface only for a test when a function parameter would do.
2. One double per seam, shared through `tests/support/`; never a second copy in a test file.
3. SSE fixtures are byte-exact recordings (keys scrubbed) or hand-written from the official docs, one file per scenario: a stream is `.sse` (`text`, `tool_call`, `thinking`, `truncated`), a refused request `.http`, named after its status (`429.http`).
4. A fake that can't fail is half a fake: give it a failure mode and test that path first.
5. Never `CHECK(co_await …)`: Catch2 names the expression more than once, and GCC 14 awaits it each time. Await into a variable, then check that.
