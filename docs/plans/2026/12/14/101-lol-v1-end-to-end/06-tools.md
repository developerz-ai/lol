# 06 — Tools and guards

> Part of [overview.md](overview.md). Depends on: 03, 04.

## Files to change (all new)
- `src/lol/tools/executor.hpp` — `Executor` interface + `LocalExecutor`; the agent calls tools only through it ([17](../../../../../idea/17-client-server.md); remote mode parked).
- `src/lol/tools/tool.hpp` — `struct Tool { name; description; schema (json); co_await run(args, Ctx&) -> ToolResult; }`, registry, repair layer (contracts § 3 aliases + coercions).
- `src/lol/tools/bash.cpp` — Boost.Process v2, process group, env, stdin `/dev/null`, nice, timeout, background tasks with wake events, output ring + full log file (`16` § Processes). Heavy classification + slot acquire (store `heavy`) or external `heavy` prefix.
- `src/lol/tools/read.cpp`, `edit.cpp` (edits[], matching ladder, line endings, miss hint, stale-read check), `write.cpp` (atomic temp+rename keeping mode, placeholder rejection), `grep.cpp` (`rg --json` or Boost.Regex walker honouring .gitignore), `glob.cpp`, `todo.cpp`, `web/fetch.cpp` (batch, parallel, Chrome headers + cookie jar, cache, main-content extraction, HTML→markdown, blocked detection → browser-MCP hint), `web/search.cpp` (duckduckgo HTML default; searxng, brave, tavily, exa, jina, provider backends; parallel queries; fixtures in `tests/fixtures/web/**`), `skill.cpp`, `undo.cpp` (store snapshots), `done_when.cpp`.
- `src/lol/tools/forge/{gh,status,wait,ci_logs,threads,reply,merge,create}.cpp` — forge tools (contracts § 3b): `gh` runner injected so tests run offline on recorded JSON (`tests/fixtures/gh/**`); verdict function pure and table-tested; GraphQL thread pagination with cursor-advance and dedup checks.
- `src/lol/tools/mcp/{client,stdio,http}.cpp` — contracts § 9 incl. live reload via config watcher, `tools/list_changed`, restart backoff.
- `src/lol/guards/guards.{hpp,cpp}` — `docs/idea/09-hygiene.md` table: inspect a bash command / write path before running → `Allow | Redirect{message}`; post-commit secret scan of the staged diff.

## Steps
1. Tool trait + registry + repair, tested with malformed inputs from research § 9 item 1.
2. bash: tests for timeout kills grandchildren, background wake, output truncation, prompt-command fails fast (stdin null), env vars present.
3. edit: golden tests per ladder step, CRLF file, "already applied", nearest-lines hint, stale read (file changed after read → error asks to re-read).
4. guards: table tests for each row (worktree path, stash, force-push to main, secret in staged diff, root scratch file → redirected path).
5. MCP: a fake stdio server (test binary) + a fake HTTP server; add/remove/change in `.mcp.json` while connected.

## Tests
`tests/tools_*_test.cpp`, `tests/guards_test.cpp`, `tests/mcp_test.cpp` (label `concurrency`), `tests/forge_*_test.cpp`.

## Done when
Every tool's schema in `15-contracts.md` § 3 is served verbatim by the registry (test compares); no child process survives its tool call's cancellation (checked via `/proc` in the test).
