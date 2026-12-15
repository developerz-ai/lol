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
