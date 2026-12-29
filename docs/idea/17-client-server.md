# 17 — Client / server: parked

**Decision `2026-12-14`: not building it.** Keep one seam so it stays cheap if it ever earns its place.

## The idea
Agent loop (models, UI, judge) on the laptop; tools (fs, bash, grep, git) on a remote box, over ssh or a password-protected server others can use.

## Why parked
- The owner's workflow already gets the benefit: ssh to the dev box and run lol there. Same tools, same box, zero new code.
- A password-protected TCP server is a remote shell to secure (TLS, auth, rate limits, multi-user isolation): large cost, and against "simple but powerful".
- What a split would add (the session living on the laptop) isn't a pain anyone has reported.

## The seam we keep (free)
Every call of a tool that works on the box, MCP servers' included, goes through `Executor` (`src/lol/tools/executor.hpp`): `co_await exec.call(tool, args, ctx) -> ToolResult`. v1 ships only `LocalExecutor`. If remote is ever needed, the cheapest version is **ssh-only**: `lol -H <host>` runs `ssh <host> lol serve --stdio` and speaks JSON-RPC over the channel; ssh does auth. No TCP server, no passwords.

## Revisit when
Someone needs one agent session to drive several boxes at once, or a team wants to share one box's tools without giving out ssh access.

The web page ([19](19-web.md), [decision 029](../decisions/029-web-and-relay.md)) is neither: loop and tools stay together in one lol on the box, and a relay shows and steers it over ssh.

## Limits
Nothing here is scheduled.
