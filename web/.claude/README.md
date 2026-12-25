# .claude/

What Claude Code reads when it works on web. Two kinds of file live here:

| Kind | Paths | Who owns it |
|---|---|---|
| **managed** | `skills/{feature,planx,verify,upgrade,design-research}/SKILL.md`, `agents/{shape,data,server,web,audit}.md` | the framework: `bunx x kit` writes them, `bunx x upgrade` refreshes them |
| **yours** | `settings.json`, `hooks/`, `kit.json`, this README, anything named `app-*` | you, from the moment it lands |

**The managed kit is enforced by `bunx x verify`.** Edit a managed file in place and the gate
fails with `X_KIT_DRIFT`; its fix, `bunx x kit`, puts the shipped text back. To change one, copy
it to `skills/app-<name>/SKILL.md` or `agents/app-<name>.md`, then add the managed name to
`"off"` in `.claude/kit.json`. A file of yours that takes a managed name is `X_KIT_SHADOWED`.
`.claude/kit.json` is the opt-in: with it, kit findings are errors; without it, one warning.

One thing here *writes*: the `PostToolUse` hook in `settings.json` reformats each file an agent
edits, in place, the moment it is saved — see [The hook](#the-hook).

| Path | What it costs | When you pay it |
|---|---|---|
| `settings.json` | nothing in context | read once per session; the hook runs per edit |
| `hooks/format-edited.ts` | nothing in context | runs after each edit, on that one file |
| `skills/*/SKILL.md` | one `description` line each | the body is read when the skill is invoked |
| `agents/*.md` | one `description` line each | the body is read only when that agent is dispatched |

## What is here

| File | For |
|---|---|
| `skills/feature` | `/feature` — a hive in this one checkout: path-disjoint slices, one gate, one PR, done when merged |
| `skills/planx` | `/planx` — a plan directory under `docs/plans/`: overview, slices, `status.yml` |
| `skills/verify` | `/verify` — run the gate; check each `fix:` line's source, scope and effect before running it |
| `skills/upgrade` | `/upgrade` — one major per hop, the report read, the kit refreshed, the gate |
| `skills/design-research` | `/design-research` — measure a reference, write `apps/web/DESIGN.md`, build, compare |
| `agents/shape.md` | the idea-stage pass: which primitive, which slice, or "do not build this" |
| `agents/data.md` | `packages/db/`, `entity.ts`, `repo.ts` |
| `agents/server.md` | actions, mutators, queries, jobs, tasks, policies, `apps/web/api/` |
| `agents/web.md` | `apps/web/site/`, pages, `packages/ui/`, tokens, i18n — reads `apps/web/DESIGN.md` first |
| `agents/audit.md` | read-only review of the paths it is given: `file:line` and the scenario that fails |

The agents are scoped by **boundary**, not by role — each one's brief is a file set it may write and
a line it may not cross. That is what makes two of them safe to run at once.

## What is deliberately not here

**No `commands/`.** A skill of the same name silently shadows a command, so there is one way:
skills.

**No skill that wraps `bunx x g`.** `bunx x g <kind> <name>` already is that command, and
`bunx x g --help` is the only list of kinds.

## The hook

One `PostToolUse` hook, `.claude/hooks/format-edited.ts`: the installed `biome check --write` on the file that was just
edited, named by the JSON the harness sends on stdin. **`--write` means it rewrites that file in
place** — the same safe fixes `biome check --write .` would make repo-wide, but your working tree
does change after every agent edit. Scoped to one file, so it costs milliseconds, and it settles
formatting arguments before they reach a diff. What biome cannot fix is shown to the agent at once,
with the command that re-checks the file, instead of surfacing later as a red `lint` step.

It is not a typecheck, because a *scoped* one does not exist: `tsc` needs the project, and even
`bunx x verify --only typecheck` checks the whole tree — and says `NOT A GATE RUN`, because green
means the run with no flag. There is no `--skip`. Run it once, when the work is otherwise done: it
queues for the machine's memory, which `bun run typecheck` does not.

## Where the rules live

`AGENTS.md` at the repo root — the conventions. `.claude/` is only the harness that reads them.
