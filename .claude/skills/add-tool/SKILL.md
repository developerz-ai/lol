---
name: add-tool
description: "Use when adding or changing a tool the model can call (bash, read, edit, grep, task, pr_*, mcp, web, …): schema, executor, prompt row, budget, guide and tests in one PR."
---

# Add or change a model-facing tool

Few tools, params over verbs, split by effect ([decision 009](../../../docs/decisions/009-few-parameterized-tools.md)): first try a param on an existing tool. A new tool or concept needs a decision record.

| Where | What |
|---|---|
| `docs/idea/15-contracts.md` § 3 | the spec row: args JSON schema and result format. `tests/tools_registry_test.cpp` compares it with the code |
| `src/lol/tools/<tool>.cpp` | local tools behind the `Executor` seam; `tools/forge/` the `pr_*` and `ci_logs` tools, `tools/mcp/` the MCP client and its one-tool gateway, `tools/web/` fetch and search. Tools the agent itself runs (`task`, `send`, `done_when`, `set_models`, `ask`) live in `src/lol/agent/`; `batch` is defined in `tools/batch.cpp` and run by `agent/batch` |
| `prompts/system.md` | the usage rule, with its why |
| `tests/tools_surface_test.cpp` | the token budget of the whole tool block: a schema that grows says so here |
| `docs/guide/` | the page a user reads when the change is visible to them |

## Steps
1. Spec first: the § 3 row.
2. Implement. Errors return a result with `is_error` and a message the model can act on.
3. Cap output; spill the full output to `tmp/lol/`, never hold it in RAM.
4. Register it in the tool list, add the prompt rule, update the surface budget from the measured number.
5. Tests in `tests/tools_<tool>_test.cpp` (or `forge_`/`mcp_`): the bad-args case first, then the happy path, the truncation and the cancellation. Forge, MCP and web tests use their fakes in `tests/support/` (`tools_forge_fakes.hpp`, `tools_mcp_fakes.hpp`, `tools_web_fakes.hpp`), never the network.
6. When the change is a behaviour change for the model, prove it with the tool-selection eval (`evals-and-ab` skill).
7. Yolo only: no confirmation, no allowlist ([decision 002](../../../docs/decisions/002-yolo-only.md)).

## Checklist: a tool is the product
Review every tool change against this list. Each item needs a test or a measured number.
- [ ] **Crisp schema.** Few params, each with a one-line description and a sane default. The common call takes one argument. It is a param on an existing tool rather than a new verb. The surface budgets in `tests/tools_surface_test.cpp` (`kToolBlockBudgetBytes` for the registry, `kWholeBlockBudgetBytes` with the agent layer) still hold. Raising one needs the measured bytes and what they buy.
- [ ] **Actionable results.** Compact, stable and structured: `path:line`, counts first, the most relevant items first. No raw noise.
- [ ] **Truncation names the next call.** It says what was cut (a count) and the exact next call that gets more (`offset`, `limit`, `path`).
- [ ] **Errors teach the fix.** What was wrong, then the one corrected call or the next step. Give the near miss: the closest path, the closest symbol, the closest line when `old` is off. Never a bare errno or a stack trace.
- [ ] **Forgiving input.** Repair the obvious: aliases, relative paths, quoting, `null` for absent. Be strict only where being wrong is dangerous: ownership, destructive writes.
- [ ] **Fast and bounded.** Stream, cap and cancel. The first useful output comes quickly on a 100k-file repo or a 200 MB file, with memory that does not grow with the input.
- [ ] **One job, done completely.** The model needs fewer calls, not more.
- [ ] **A test per error message and per truncation hint**, written from the model's side: the call it makes and the text it gets back.
- [ ] **The description is a prompt.** It is reviewed like code and stays provider-neutral.
