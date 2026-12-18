# 04 — reminders the spec promises

Depends on: 01. Owns:
- `src/lol/tools/state.*`, `src/lol/tools/file_state*`
- `src/lol/tools/mcp/**`
- `tests/tools_state_*`, `tests/tools_mcp_*`

## Steps
1. **File changed on disk.**
   - Before each step, the file-state map is checked against its hashes: stat first, then hash only when mtime or size moved.
   - Each path that changed is pushed as a reminder, naming who changed it where that is known (spec `15:144,148`). Today it shows up only as an edit error (`tools/state.cpp:137`).
2. **MCP server online.** When a server connects after the run started, push "mcp server <name> is up: its tools are callable via mcp".
3. **Give-up test.** A server that never connects is abandoned after 6 tries, with the message the user sees (`tools/mcp/manager.cpp:135-138`).

## Tests
- `ctest -R 'reminder|mcp'`. The changed-file case runs in a temp repo with a fake clock (skill `fakes-and-fixtures`).

## Done when
- The tests above pass, along with `bin/check src/lol/tools/state.cpp src/lol/tools/mcp`.
