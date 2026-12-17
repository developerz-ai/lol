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

**Amended 2026-12-17: `batch`, measured.** Models that send one tool call per reply pay a round trip, and with it the whole context, for each call. lol already runs the calls of one reply side by side, so the fix is to let such a model put several calls in one.
- One tool, `batch {calls: [{tool, args}]}`, at most 10. It is no tool of its own: the agent loop opens it into its calls before anything runs, so every guard, the loop guard, the output caps, the record gate, the judge's record and the user's view apply to each call as if it had come alone. Reads still run side by side and the rest in order, by the loop's own rule. A failed `edit` or `write` skips the batch's later calls, which were written expecting the change; nothing else stops it. No batch inside a batch. ([15 § 3](../idea/15-contracts.md))
- It is the second tool that is neither all-read nor all-write (after `mcp`): its effect is that of its calls.
- Measured in `evals/results/2026-12-17-batch-ab.md`, in the eval container: on glm-5.1, 60 % of calls came in batches, calls per round trip rose from 2.29 to 3.34 and the cost per call fell from $0.0064 to $0.0039. deepseek-v4.1-flash, which already sends parallel calls, never used it. The definition is 349 bytes and the system prompt names it in its rule on parallel calls, 33 bytes longer than before (about 95 tokens together) on every request; the block budget went from 7,500 to 7,550 for it.
- Offered to every agent. The quirks table describes hosts, not models, so it cannot say which model sends one call per reply, and a model that does not need `batch` ignores it at the price above.
