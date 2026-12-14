# 18 — Many windows: how a real busy dev runs lol

The target user: ~10 VPSes, ~40 VS Code windows (Remote-SSH), each with lol in the integrated terminal, each on a different project. lol adds nothing heavy for this. The window itself is the dashboard.

## What lol does
| Trick | Effect |
|---|---|
| **Terminal title** (OSC 0/2), updated with the status line: `lol · treasury · ~25m · PRs 1/3` / `✓ lol · treasury · done` / `⏸ lol · site · blocked` | every VS Code tab and window title shows the run's state; `Ctrl-R` window switcher becomes a status board |
| **Bell** (`\a`) on done, blocked, or judge gaps needing nothing from the user (i.e. finished) | VS Code marks that terminal; the OS can notify |
| Status line + ~10-min pulse ([10](10-ui.md)) | the glance when you switch to the window |
| One small process per window ([12](12-architecture.md) budgets), shared `lol.db` + heavy queue per box ([06](06-worktrees-and-queues.md)) | 4 lols on a VPS don't fight for RAM or OOM on gates |

## Not building
Cross-box dashboards, `ps` across hosts, push-notification integrations, run queues. The windows, the titles and the bell cover it; anything more is a separate tool.

## Limits
Titles need a terminal that honours OSC 0/2 (VS Code, tmux with `set-titles on`, most emulators).
