# Idea — the design of lol

Read in order the first time; each file stands alone after that. `As of 2026-12-25`: built as on main (v1.10), except what a file marks as planned; what is open is in [00-thesis.md § Limits](00-thesis.md#limits). How to use lol is in [the guide](../guide/README.md).

| File | Hook |
|---|---|
| [00-thesis.md](00-thesis.md) | why lol: yolo only, autonomy, done means verified, not building |
| [01-cli.md](01-cli.md) | the whole CLI: flags, REPL commands, keys, exit codes |
| [02-providers-and-profiles.md](02-providers-and-profiles.md) | providers-only config (url + key), live model names, auto-detected context/prices, mixing providers in words, a router's pool |
| [03-agent-loop.md](03-agent-loop.md) | loop, tools, context, compaction, the judge that never lets it stop early |
| [04-commands.md](04-commands.md) | a plain line or a run, `/goal`, `/planx`, `/feature`, `/init` (new vs existing repo), `/resume`, `/model`, `/effort` |
| [05-subagents.md](05-subagents.md) | the hive: main is the boss, workers in the background on file sets as locks, roles → models (auto staff), the rare `advisor` |
| [06-worktrees-and-queues.md](06-worktrees-and-queues.md) | worktrees under `.claude/worktrees/`, message / heavy / run queues |
| [07-storage.md](07-storage.md) | `~/.lol/lol.db` (sessions kept a week, then the latest 4), `.claude/`, `./tmp/lol/` |
| [08-prompts-and-skills.md](08-prompts-and-skills.md) | built-in prompts and skills; what lol imports from a repo |
| [09-hygiene.md](09-hygiene.md) | the only guards: repo cleanliness, redirect never ask |
| [10-ui.md](10-ui.md) | status line: tokens, subagent tokens, cost, ETA, PRs |
| [11-release-and-site.md](11-release-and-site.md) | releases, `lol update`, the Pages site |
| [12-architecture.md](12-architecture.md) | C++23 stack, modules, arenas + RAII, budgets, CI |
| [13-roadmap.md](13-roadmap.md) | the milestones M0 to M7, each with done-when |
| [14-inspirations.md](14-inspirations.md) | what we took from whom, and what we skipped |
| [15-contracts.md](15-contracts.md) | exact shapes: messages, dialects, tool schemas, judge, events, MCP, embedding |
| [16-systems-tricks.md](16-systems-tricks.md) | memory, sockets, processes, SQLite, terminal, fs, MCP tricks |
| [17-client-server.md](17-client-server.md) | parked: agent here, tools there; the Executor seam we keep |
| [18-fleet.md](18-fleet.md) | one bash window to 40 VS Code windows: same binary, terminal title + bell |
| [19-web.md](19-web.md) | lol.developerz.ai: every server on one page, the relay, sessions, care of the box |
