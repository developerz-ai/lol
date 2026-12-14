---
description: Write a self-contained implementation plan under docs/plans/ for another agent to execute. Use for plan, planx, design the work, break this down.
argument-hint: <what you want planned>
allowed-tools: Read, Glob, Grep, Bash, Write, Agent
---

# /planx — plan a piece of work in lol

**Plan only.** No implementation, no edits outside the plan directory. A plan on disk survives the session; one in context dies with it.

## Goal

$ARGUMENTS

## Steps

1. Resolve the directory: `date +%Y/%m/%d`, then the highest committed `1NN-*` under `docs/plans/<YYYY>/<MM>/<DD>/` plus 1, else `101`. Slug kebab-case, ≤5 words.
2. Read `docs/idea/README.md` and the idea docs the goal touches. The idea docs are the spec; a plan that contradicts one says so under Risks and proposes the doc change as a slice.
3. Explore read-only, in parallel (Explore agents) when the area is wide. Every premise in the ask gets checked against `src/`, `docs/` and `git log`; a disproved one goes under Risks with the `file:line`.
4. Preflight + decisions: check and fix what the work needs (toolchain, vcpkg deps, `gh auth status`, green `main`); decide every open question with a one-line why. Both go in `overview.md`.
5. Write `overview.md`: goal (1-2 sentences), context (`path:line` facts only), slices in execution order with a one-line hook, done when (verifiable: `bin/check`, a `lol -p` smoke, a test name), risks.
6. One `<NN>-<area>.md` per path-disjoint area (`01-net-client.md`, `02-tools.md`, `03-tui.md`): depends on · files to change (`path:line` — what, why) · steps · tests (doctest file, the `ctest -R` filter) · done when.
7. Write `status.yml`: `plan, title, status, created_by, worked_by, owner, percent, current_focus, slices, evidence, works, tried_failed, deviations, next_step, last_updated`.
8. Add a line to `docs/README.md` § Plans.

## Rules

- Reference, never restate: cite `path:line`; never paste code.
- Self-contained: the executor reads `overview.md`, its slice, and what they cite.
- Slice boundary = exclusive file set = one agent in `/feature`. Two slices needing one file are one slice.
- `status.yml` is the only tracker; no checkboxes in `.md`.
- Skip the plan for a one-file fix; say so.
