# /planx

Plan only, and fast: minutes, not hours. Write exactly what `/feature` needs to execute without stopping (preflight done, decisions made, slices cut) and nothing more. No implementation, no edits outside the plan directory. The plan is the handoff: an agent with no memory of this session executes it from the files alone.

## Goal
{{args}}

## Run
1. **Directory**: `docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/`. Date from `date +%Y/%m/%d`. `1NN` = highest committed `1NN-*` that day + 1, else `101`. Slug kebab-case, ≤ 5 words.
2. **Explore** read-only first, in parallel (`task` role `explore`) when wide: similar features, naming, error handling, tests, config, contracts. Every premise in the goal is checked against the code and `git log`; a disproved one goes under Risks with its `file:line`.
3. **Preflight, so `/feature` never stops**: check and fix now everything the work will need: tools and dependencies (install), credentials and access (`gh auth status`, keys from env/`.env*`/vault/infra repo, DB/infra reach), the gate runs and the default branch is green (red → its fix is slice 00), services, disk/RAM. Record what you checked and set up.
4. **Decide everything**: every open question the work implies gets a decision of record with a one-line why. Only what the code, docs and context can't settle (spending money, a real product/taste choice) goes into **one** `ask` call, max 4 picks, recommended option first; the answers (or defaults after 60 s) become decisions too.
5. **Write** `overview.md`: Goal (1–2 sentences, what + why) · Context (only facts the executor needs, as `path:line`) · **Preflight** (checked / set up) · **Decisions** (each: choice — why) · Slices in execution order, one-line hook each · Done when (verifiable) · Risks.
6. **Write** one `<NN>-<area>.md` per path-disjoint area of work: `> Part of overview.md. Depends on: <NN|none>` · Files to change (`path:line` — what, why) · Steps (ordered, concrete; point at code to mirror) · Tests (what, which command) · Done when.
7. **Write** `status.yml`:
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
8. Index it: a line in `docs/README.md` (or `docs/plans/README.md`) when the repo keeps one.

## Rules
- Slice boundary = an exclusive file set = one agent in `/feature`. Two slices needing one file are one slice.
- Reference, never paste code. Fragments and tables. No checkboxes in `.md`: `status.yml` is the only tracker.
- Every decision is made in the plan. An open question you can answer from the code is not open. The rest: `ask` once (step 4), else the most defensible choice, marked as a decision.
- A one-file fix needs no plan: say so and stop.
- Land the plan: its own docs-only PR, merged on green (or a commit when the repo has no PR flow). "Merge the plan" means exactly this, never implementation.

Output: `✓ docs/plans/…/ (overview.md, <n> slices, status.yml)` then `Next: /feature docs/plans/…/`.
