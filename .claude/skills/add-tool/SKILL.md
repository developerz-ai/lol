---
name: add-tool
description: "Use when adding or changing a tool the model can call (bash, read, edit, grep, …): schema, executor, prompt row, tests in one PR."
---

# Add or change a model-facing tool

1. Spec first: the row in `docs/idea/15-contracts.md` § 3 (args JSON schema + result format).
2. Implement in `src/lol/tools/<tool>.cpp` behind the `Executor` seam. Errors return `ToolResult{is_error = true}` with a message the model can act on.
3. Cap output (head/tail 2000 lines, 50 KB); spill the full output to `tmp/lol/`.
4. Add the tool to the tool list the agent sends, and its usage rule (with its why) to `prompts/system.md`.
5. Tests in `tests/tools_<tool>_test.cpp`: the bad-args case first, then the happy path, the truncation and the cancellation.
6. Yolo only: no confirmation, no allowlist ([decision 002](../../../docs/decisions/002-yolo-only.md)).
