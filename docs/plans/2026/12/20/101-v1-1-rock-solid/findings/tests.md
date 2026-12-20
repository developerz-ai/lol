# Findings: tests that would have caught this

| ID | What | Why | Done |
|---|---|---|---|
| QA10 | **Strict fakes**: one checker for every fake provider: thinking form per model, thinking bound to its prefix, every call answered, roles, empty text, ≤ 4 cache marks, valid UTF-8. A violation gets the vendor's real 400 body | The Claude 400 passed a green gate | all e2e run on it |
| DZ-5 | **Replays**: `tests/e2e/replay_test.cpp` finds every JSON in `fixtures/replays/`: the replies in order, the starting files, the expected end (exit, files, refused calls), a ceiling of 1.2× the bytes sent. `scripts/` cuts one from a session in `lol.db` and renames what is private | Free, the same every time; a bug becomes a file, and context cost a regression test | 10 from this plan's repros, each seen red |
| QA9 | **Fuzzing**: `tests/fuzz/<parser>.cpp` behind `LOL_FUZZ` (Clang): SSE, the three decoders, HTML, shell guards, diff scan, markdown, frontmatter, edit matching, globs; then tool arguments, TOML, MCP JSON, cookies, gunzip. Equivalence too: SSE split anywhere, stream = whole | 16 says the parsers are fuzzed; they are not | corpus replay in `bin/check`, 5 min each nightly |
| QA8 | **No sleeping**: `LOL_TEST_*` for the 30 s status line (`headless.cpp:197`, seat ui), the clock at `wiring_test.cpp:671`, a one-shot hang at `:788`, an injected git limit | ~100 s of e2e time | no e2e over 5 s |
| QA7 | **No stopwatches**: order and events, or a bound 10× the expected; list: `app_command_test.cpp:186,236,483`, `tools_bash_test.cpp:312`, `net_client_test.cpp:674,1056,1061`, `mcp_manager_test.cpp:293`, `mcp_stdio_test.cpp:274` (each edited by its module's slice) | 2 of 7 red runs were timing | nightly: `[concurrency]` 20× under load |
| PS-lint | **Reference lint**: every `tool {param}`, action and command in prompts, skills and reminders exists in the registry | Four prompt lines promise what is not there | red on today's `system.md:58` |
| — | **Coverage, nightly**: a number per module, no gate | `tools`, `guards`, `app` have the fewest tests per line | report in the job summary |
