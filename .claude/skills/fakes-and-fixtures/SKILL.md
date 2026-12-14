---
name: fakes-and-fixtures
description: "Use when writing a test that needs a provider, network, process, clock, filesystem or terminal: use or add a fake in tests/support, never the real thing."
---

# Fakes and fixtures

| Need | Use | Never |
|---|---|---|
| a model | the scripted fake provider (`tests/support/provider_fakes.hpp`) or the local SSE server replaying `tests/fixtures/sse/<dialect>/*.sse` | a live API, a key |
| HTTP | a Beast server on `127.0.0.1:0` | a public URL |
| processes | the fake executor / process runner | the real shell, except in `tools_*` tests that prove process hygiene |
| time | the fake clock | `sleep` in a test |
| files | a temp dir owned by the test (removed in its destructor) | the repo tree or the real `$HOME` |
| terminal | the fake terminal sink | stdout |

## Rules
1. A double goes behind the smallest interface the code already has. Do not add an interface only for a test when a function parameter would do.
2. One double per seam, shared through `tests/support/`; never a second copy in a test file.
3. SSE fixtures are byte-exact recordings (keys scrubbed) or hand-written from the official docs, one file per scenario: `text`, `tool_call`, `thinking`, `usage`, `error_429`, `truncated`.
4. A fake that can't fail is half a fake: give it a failure mode and test that path first.
