# 003 — Three workflow commands

**Context.** In 6 months of daily use the commands that mattered were `/feature` (194), `/goal` (159), `/planx` (72). `/goal` existed only because `/feature` stopped before done.

**Decision.** Built-in workflow commands are `/planx`, `/feature`, `/init`. `/feature` carries the goal loop (a judge re-prompts until done-when holds). No `/goal`. Housekeeping (`/model`, `/exit`, `/clear`, `/compact`, `/resume`, `/usage`) isn't workflow. Repo commands in `.claude/commands/` still load.

**Consequences.** One thing to type for "build it". New workflow ideas become skills, not commands.

2026-12-14
