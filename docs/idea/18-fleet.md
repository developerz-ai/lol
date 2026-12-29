# 18 — One terminal to forty windows

The default user: **one Linux box, one bash window, one lol.** Type `lol`, give it a goal, go do something else. Everything in these docs works there with zero setup (an API key in the env is enough, [02](02-providers-and-profiles.md)).

The same binary scales up without new concepts: a few lols in tmux panes, or the heavy end, ~10 VPSes and ~40 VS Code windows (Remote-SSH), each with lol in its terminal on a different project. lol adds nothing heavy for that either. The window itself is the dashboard.

## What lol does
| Trick | Effect |
|---|---|
| **Terminal title** (OSC 0/2), updated with the status line: `lol · treasury · build 60% · ~25m · 2 PRs · ~$3` / `✓ lol · treasury · done` / `⏸ lol · treasury · paused` (Esc) / `⏸ lol · treasury · resumes 14:05` (out of fuel) / `⏸ lol · treasury · waiting for openrouter since 14:05` (provider down) / `⏸ lol · site · provider error: openrouter/z-ai/glm-5.4: 402 — …` (what only a person can fix, in its own words: no credit, a refused key, a file lol cannot read) / `✗ lol · treasury · stopped` (the run ended without being done; its reason when known) / `? lol · sales · 2 picks` (asking, [10](10-ui.md) § Up-front picks) / `lol · treasury` (idle, no run) | every VS Code tab and window title shows the run's state; `Ctrl-R` window switcher becomes a status board |
| **Bell** (`\a`) when a run turns done, blocked, stopped or asking (once per change; `app/title.cpp` `rings_bell`) | VS Code marks that terminal; the OS can notify |
| Status line + ~10-min pulse ([10](10-ui.md)) | the glance when you switch to the window |
| One small process per window ([12](12-architecture.md) budgets), shared `lol.db` + heavy queue per box ([06](06-worktrees-and-queues.md)) | 4 lols on a VPS don't fight for RAM or OOM on gates |

## Not building
In the CLI: cross-box dashboards, `ps` across hosts, push notifications, run queues. The windows, the titles and the bell cover it. The separate tool for more is the web page: every box, its sessions and their progress, also from a phone ([19](19-web.md)).

## Limits
Titles need a terminal that honours OSC 0/2 (VS Code, tmux with `set-titles on`, most emulators).
