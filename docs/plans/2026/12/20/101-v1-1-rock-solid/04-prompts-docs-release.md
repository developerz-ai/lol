# 04 — PR 4: prompts, docs, v1.1.0

> Part of [overview.md](overview.md). Depends on: 02, 03 (it names what they built). **Hard** in taste, small in lines. 3 seats.

**Aim:** strong models, pointed at products people use, and left to work.

**Strategy**
- Trust the model: give it the goal, the user, the taste, and the facts of this harness it cannot know. Cut ritual and everything said twice; never the high bar.
- Voice: elite and proud, in few words. High expectations stay, said outright: great things are expected of it, and the bar is what the user gets.
- Pay for each new line with a deleted one: `system.md` never passes 16,000 B.
- The session that made this plan is the model for how lol works: hunters per area on strong models, skeptics after them, a third sweep for the gaps; findings written once by who found them; a user who adds wishes as it goes, each taken up and answered in a line.
- Prove it free: golden renders, the reference lint, dry judge cases. Taste is read by a fresh agent, old against new.

| Seat | Owns | Findings |
|---|---|---|
| prompts | `prompts/**`, `tests/{embed,evals_surface}_test.cpp`, `evals/**` (dry) | [prompts-skills](findings/prompts-skills.md). Strongest model |
| skills | `skills/**` | same file, § Skills. `deep-dive`, `hive` and `planx` carry: own findings file per agent, plan = strategy, few big PRs, seats ready to dispatch |
| docs | `README.md`, `SECURITY.md`, `docs/guide/**`, `docs/idea/**`, `docs/decisions/README.md`, `CLAUDE.md` | [docs](findings/docs.md) |

**Order:** prompts and skills, then docs, then the release (`release` skill): soak, bench on the musl binary, `v1.1.0-rc.1`, a day of real use, `v1.1.0`.
**Gate:** `heavy bin/check`, `evals/run.sh judge --dry-run --lol build/debug/lol`.
**Done when:** no rule lives twice · the reference lint is green · § Limits is true line by line · `v1.1.0` is published and `lol update` from 1.0.x reaches it.
