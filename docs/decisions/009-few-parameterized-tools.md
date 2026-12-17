# 009 — Few parameterized tools, split by effect, behind a measured budget

**Context.** Every tool definition is re-sent on every model step, used or not. The v1 surface had seven forge tools (one per PR verb), two web tools, and every user MCP server's tools mounted one schema each, so a 40-tool server alone added tens of kilobytes to each step. Capping the list would hide capability, and a hidden capability reads as impossible: the agent invents a workaround.

**Decision.**
- The core file tools keep their names (`bash` `read` `edit` `write` `grep` `glob`), because models are trained on them.
- Everything else is a few tools with an `action` enum in one flat object, never a `oneOf` union, split by effect:
  - forge is `pr` (read: status, threads, logs, wait) and `pr_write` (create, reply, merge);
  - web is one read-only `web` (fetch or search);
  - user MCP servers sit behind four constant gateway tools (`mcp_list_tools`, `mcp_describe_tools`, `mcp_call`, `mcp_fetch_result`) whose size does not move with what is connected.
- Reads are `{}`-callable, and `null` means absent.
- One definition per tool is built at tiers through an action allowlist. A refused action says why and what to do.
- The serialized tool block has a byte budget and a tool-count budget, asserted by a test, and a generated inventory (`docs/tool-inventory.md`) the same test keeps in sync. Tokens are an estimate (bytes / 4), because lol talks to many providers.

**Consequences.**
- MCP tools cost one `mcp_list_tools` (and, for long-tail schemas, one `mcp_describe_tools`) round trip on first use, and a flat amount on every step after.
- Forge and web calls name an `action`; prompts and skills use the new names.
- A tool or action that grows the block past budget fails the gate, so the number changes only in a reviewed diff with its reason.

2026-12-15

**Amended 2026-12-17: one MCP tool, and what is not needed is not offered.** Measured on the surface of 2026-12-16, the prose and the four gateway tools were most of the block.
- The four gateway tools are one, `mcp` (list, describe, call, fetch). It is the only tool that both reads and acts: splitting it by effect would cost a second definition on every step, and what a `call` does is up to the server anyway. So "may run in parallel" is decided per call, a read-only agent still runs only tools marked `readOnlyHint`, and a call with no `action` never acts.
- `mcp` is offered only when a server is configured. The list is fixed when an agent's run starts, so the cached prefix never changes mid-run.
- `web` has no `action`: `urls` or `queries` already says it.
- `send` stays beside `task`. Folding it into `task {id}` was tried: the weaker model then reached a running agent in 12 of 30 first calls instead of 30 of 43. `task {id}` to a running agent still delivers the prompt as mail instead of refusing it.
- Descriptions say when to use a tool and what breaks a call. Anything the result or the error says anyway is gone, unless a measurement showed that a sentence carries weight: `skill` kept its full text for that reason.
