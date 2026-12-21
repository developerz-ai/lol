---
description: Write a self-contained implementation plan under docs/plans/ for another agent to execute. Use for plan, planx, design the work, break this down.
argument-hint: <what you want planned>
allowed-tools: Read, Glob, Grep, Bash, Write, Agent
---

# /planx — plan a piece of work in lol

**Plan only.** No implementation, no edits outside the plan directory. A plan on disk survives the session; one in context dies with it.

## Goal

$ARGUMENTS

**Three things, three places:** findings = the problems · plan = the strategy · `/feature` = the execution, later, in a new session that knows only the files.

```
docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/
  overview.md            goal, context, the PRs, decisions, done when, risks
  <NN>-<name>.md         one per PR: strategy + seat table
  findings/<area>.md     the problems, raw, to the point; one file per hunter
  status.yml             the only tracker
```

## Steps

1. Resolve the directory: `date +%Y/%m/%d`, then the highest committed `1NN-*` under `docs/plans/<YYYY>/<MM>/<DD>/` plus 1, else `101`. Slug kebab-case, ≤5 words.
2. Read `docs/idea/README.md` and the idea docs the goal touches. The idea docs are the spec; a plan that contradicts one says so under Risks and puts the doc change first in its PR.
3. **Find.** Read-only on `src/`, in parallel when the area is wide: one agent per area, strong models where bugs are subtle. Each writes its own `findings/<area>.md` (its only write in the repo; nobody else edits it) and answers in a few lines: counts, the worst three, what it did not cover. Why: findings retyped by the coordinator cost twice and lose detail. One table row per problem: `ID severity | path:line | problem → hint | the test that bites`.
4. **Disprove, then look for gaps** (a deep dive; skip for a small plan). Fresh agents try to refute the findings through the real binary, the hints too; what falls is struck. Then one pass over what no report covered. Every premise in the ask is checked against `src/`, `docs/` and `git log`; a disproved one goes under Risks with the `file:line`.
5. Preflight + decisions: check and fix what the work needs (toolchain, vcpkg deps, `gh auth status`, green `main`); decide every open question with a one-line why. Both go in `overview.md`.
6. **Write the strategy.** As few, big PRs as the work allows (each costs a full CI run and a review round): cut only where one side ships without the other. One `<NN>-<name>.md` per PR: aim · strategy (how to go about it, in what order, what to be careful of; not the solution, which belongs to the seat that reads the code) · waves · **seat table** (seat | owns: an exclusive file set | findings file | strategy in a line | model: `cheap` for most seats, `strong` for a hard one, or one the user named) · gate · done when.
7. Write `status.yml`: `plan, title, status, created_by, worked_by, owner, percent, current_focus, slices, prs, evidence, works, tried_failed, deviations, next_step, last_updated`.
8. Add a line to `docs/README.md` § Plans. Land the plan as its own docs-only PR.

## Rules

- Concise, to the point. No story, no repeats.
- Ready for a hive: `/feature` must be able to dispatch every seat from the seat table alone. A seat = an exclusive file set = one agent; two seats needing one file are one seat, or one owns it and the other asks by mail.
- Self-contained: the executor reads `overview.md`, its PR file, the findings it names, and what they cite.
- Reference, never restate: cite `path:line`; never paste code.
- `status.yml` is the only tracker; no checkboxes in `.md`.
- Skip the plan for a one-file fix; say so.
