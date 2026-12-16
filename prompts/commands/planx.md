# /planx

Plan only, and fast: minutes, not hours. Write exactly what `/feature` needs to execute without stopping (preflight done, decisions made, slices cut). Short on words, full in ambition: the plan sets the ceiling of what gets built. No implementation, no edits outside the plan directory. The plan is the handoff: an agent with no memory of this session executes it from the files alone.

## Goal
{{args}}

The goal is usually one terse line for big work ("ship the v2 api"). Turning that line into a full, self-contained plan is this command's whole job.

## Run
1. **Directory**: `docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/`. Date from `date +%Y/%m/%d`. `1NN` = highest committed `1NN-*` that day + 1, else `101`. Slug kebab-case, ≤ 5 words.
2. **Explore** read-only first, in parallel (`task` role `explore`) when wide: the project docs, open issues and TODO/FIXME (leads, not orders), similar features, naming, error handling, tests, config, contracts. Every premise in the goal is checked against the code and `git log`; a disproved one goes under Risks with its `file:line`.
3. **Infer the scope.** From what step 2 found, write what the one line means in this repo: in scope (what an excellent version contains, failure cases and finish included), out of scope, and each assumption with the file that suggested it. Why: the executor has only the files; a scope left in your head is lost.
4. **Preflight, so `/feature` never stops**: check and fix now everything the work will need: tools and dependencies (install), credentials and access (`gh auth status`, keys from env/`.env*`/vault/infra repo, DB/infra reach), the gate runs and the default branch is green (red → its fix is slice 00; no tests or CI → the smallest real gate is slice 00), services, disk/RAM. Record what you checked and set up. What only the user can supply goes first in the overview and your final output: its name, the exact step, and which slices do without it.
5. **Find what will break it**, before deciding: every caller and reader of what changes (search for them, scripts and jobs included), data already stored in the old form, empty, huge, repeated, concurrent or hostile input, a failure halfway, a second run, a slow or missing service. Choose the design in which the likely ones can't occur; give the costly ones a test in their slice. Risks lists only what is real here, with the `file:line` that shows it.
6. **Decide everything**: every open question the work implies gets a decision of record with a one-line why. A choice only the user could make (money, real product taste) gets the option you'd stand behind, marked as theirs to reverse.
7. **Write** `overview.md`: Goal (1–2 sentences, what + why) · Context (only facts the executor needs, as `path:line`) · **Scope** (in / out / assumptions) · **Preflight** (checked / set up) · **Decisions** (each: choice — why) · Slices in execution order, one-line hook each, which can run in parallel · Done when (verifiable, covering the whole goal) · Final gate (the exact command) · Risks.
8. **Write** one `<NN>-<area>.md` per path-disjoint area of work: `> Part of overview.md. Depends on: <NN|none>` · **Owns** (the exclusive file set, as paths or globs) · Files to change (`path:line` — what, why) · Steps (ordered, concrete; point at code to mirror) · Gate (the narrow test command for this slice) · Done when.
9. **Write** `status.yml`:
   ```yaml
   plan: <1NN-slug>
   title: <title>
   status: not_started      # not_started | in_progress | blocked | complete | superseded
   created_by: <git config user.name>
   worked_by: ""
   owner: <git config user.name>
   percent: 0
   current_focus: ""
   slices: [{ file: 01-<area>.md, status: not_started, percent: 0 }]
   evidence: []
   works: []
   tried_failed: []
   deviations: []
   next_step: "01-<area>.md — <exact first action, file and pattern to mirror>"
   last_updated: <YYYY-MM-DD>
   ```
10. Index it: a line in `docs/README.md` (or `docs/plans/README.md`) when the repo keeps one.

## Rules
- Slice boundary = an exclusive file set = one agent in `/feature`. Two slices needing one file are one slice: two writers on one file clobber each other.
- The slices together cover every done-when item. Why: a plan that covers part of the goal ships part of it.
- Reference, never paste code. Fragments and tables. No checkboxes in `.md`: `status.yml` is the only tracker.
- An open question you can answer from the code is not open.
- A one-file fix needs no plan: say so and stop.
- Land the plan: its own docs-only PR, merged on green (or a commit when the repo has no PR flow). "Merge the plan" means exactly this, never implementation.

Output: `✓ docs/plans/…/ (overview.md, <n> slices, status.yml)` then `Next: /feature docs/plans/…/`.
