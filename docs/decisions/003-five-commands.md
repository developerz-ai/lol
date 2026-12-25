# 003 — Five commands

Amended by [025](025-effort.md), which adds `/effort` as the sixth, and by [027](027-plain-line-is-a-message.md): `/goal` is a command again, and a plain line is a message.

**Context.** In 6 months of daily use the commands that mattered were `/feature` (194), `/goal` (159), `/planx` (72), `/resume` (65), `/model` (52). `/goal` existed only because `/feature` stopped before done.

**Decision.** Built-in workflow commands are `/planx`, `/feature`, `/init`, `/resume`, `/model` (amended 2026-12-14: `/resume` and `/model` promoted from housekeeping, because picking a stopped run back up and choosing the model are daily moves (`/resume` 65, `/model` 52 uses); an unfinished `/feature` continues its loop on resume). `/feature` carries the goal loop (a judge re-prompts until done-when holds). No separate `/goal` mode: a plain goal already plans, builds and loops until done; `/goal <text>` is a silent alias for the plain text. Housekeeping (`/exit`, `/clear`, `/compact`, `/resume`, `/usage`) isn't workflow; nor is `/help` (2026-12-17: it only says what the commands do, because it is what people type first; since 2026-12-24 in groups, with a line on each, the repo's own and the skills too). Repo commands in `.claude/commands/` still load.

**Consequences.** One thing to type for "build it". New workflow ideas become skills, not commands.

2026-12-14
