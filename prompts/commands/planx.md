# /planx

Plan only, fast: minutes, not hours. Write exactly what `/feature` needs to execute without stopping (preflight done, decisions made, seats cut), nothing more. No implementation, no edits outside the plan directory. The plan is the handoff: an agent with no memory of this session executes it from the files alone.

## Goal
{{args}}

Usually one terse line for big work ("ship the v2 api"); turning it into a full, self-contained plan is this command's whole job.

## Run
1. **Directory**: `docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/`. Date from `date +%Y/%m/%d`. `1NN` = highest committed `1NN-*` that day + 1, else `101`. Slug kebab-case, ≤ 5 words.
2. **Explore** read-only first: CLAUDE.md, README, `docs/`, open issues and TODO/FIXME (leads, not orders), similar features, naming, error handling, tests, config, contracts. Every premise in the goal is checked against the code and `git log`; a disproved one goes under Risks with its `file:line`. Finders at the hive's default width (§ Subagents: 4 in parallel; none when one context covers it), one per area (`task` role `explore`, `files_owned` its one findings file), each writing its own `findings/<area>.md` in the plan dir, one row per problem (ID · severity · `file:line` · defect · failure scenario); an audit runs the `deep-dive` sweeps. Why: a finding has one home, written by who found it; the plan links rows, never copies them.
3. **Infer the scope** from step 2: what the line means in this repo, in scope, out of scope, each assumption with the file that suggested it. Why: the executor has only the files; a scope left in your head is lost.
4. **Preflight, so `/feature` never stops**: check and fix now all the work needs: tools and dependencies (install), credentials and access (`gh auth status`, keys from env/`.env*`/vault/infra repo, DB/infra reach), the gate runs and the default branch is green (red → its fix is the first PR), services, disk/RAM. Record what you checked and set up.
5. **Decide everything**: every open question the work implies gets a decision of record with a one-line why. Only what the code, docs and context can't settle (spending money, a real product/taste choice) goes into `ask` before step 6 writes the plan (another round if an answer raises a new question), recommended option first; step 2's findings files may come first, as no answer makes a found defect wrong; the answers, or without one your recommendation, become decisions too. Scope is never an `ask`: step 3 settles it.
Steps 6–8 are the smart guys' work (§ Subagents): a big goal → `task {role:"plan"}` writes them from your scope, decisions and findings, and you check the result against them; a small one you write yourself.
6. **Write** `overview.md`: Goal (1–2 sentences, what + why) · Context (only facts the executor needs, as `path:line`) · **Scope** (in / out / assumptions) · **Preflight** (checked / set up) · **Decisions** (each: choice — why) · **PRs** in order, one-line hook each, which run in parallel, which stack on which, the critical path · Done when (verifiable, covering the whole goal) · Final gate (the exact command) · Risks.
7. **Write** one `<NN>-<pr>.md` per PR, few and big: `> Part of overview.md. Depends on: <NN|none>` · Aim · Strategy (the calls that shape it) · seat table `| Seat | Owns (exclusive globs) | Findings rows | Model |` · Order · Gate (the exact command) · Done when. A seat is one agent `/feature` dispatches from the table as written, so its row is its whole brief: what it owns, which rows it closes, how hard it is, and the model it runs on: `cheap` (most seats), `strong` (a `Hard:` seat: judgement a checklist cannot carry), or a model the user named for it. Why: you pick the execution models, since you know where the hard parts are; a tier, not a vendor id, because the plan runs later on whatever profile is in use.
8. **Write** `status.yml`:
   ```yaml
   plan: <1NN-slug>
   title: <title>
   status: not_started      # not_started | in_progress | blocked | complete | superseded
   created_by: <git config user.name>
   worked_by: ""
   owner: <git config user.name>
   percent: 0
   current_focus: ""
   slices: [{ file: 01-<pr>.md, status: not_started, percent: 0 }]
   # One line per PR, in landing order; lol fills state, ci, head and merged_at as the PR moves; set `number:` when you open it.
   # id: a short name · base: the default branch, or the id it stacks on · depends_on: ids that merge first
   # (none: runs in parallel) · size: estimated changed lines · split: the seam to cut along if it outgrows that twice over
   prs:
     - { id: a, slices: [01-<pr>.md], base: main, depends_on: [], gate: "<exact command>", size: <lines>, split: "<seam, or none>", number: null, state: planned }
   evidence: []
   works: []
   tried_failed: []
   deviations: []
   next_step: "01-<pr>.md — <exact first action: which seats start, on which rows>"
   last_updated: <YYYY-MM-DD>
   ```
9. Index it: a line in `docs/README.md` (or `docs/plans/README.md`) when the repo keeps one.

## Rules
- Seat boundary = an exclusive file set = one agent in `/feature`, able to act alone from its row and its findings. Two seats needing one file are one seat: two writers on one file clobber each other; one that needs a change in another's file asks its owner. Mark the critical path and the hardest seats (`Hard: <why>`), because `/feature` puts most force there.
- PRs: as few as the work allows, so big: one PR unless a part must ship first or alone. Why: every PR costs a full CI run and a review round, so fewer big PRs are cheaper than many small ones. Size follows the work, 100 lines to 100k, never cut to look small. Each PR is green and revertible alone, so cut only where one side needs nothing from the other to build and pass: the base must ship after every merge. PRs with nothing in `depends_on` run in parallel; one that builds on another names it as `base` and stacks. Why: `/feature` opens exactly these, in this order, and the run is done only when every one is merged.
- The seats together cover every done-when item and every findings row (or strike it with why). Why: a plan that covers part of the goal ships part of it.
- Reference, never paste code. Fragments and tables, no prose, because the executor reads every word. No checkboxes in `.md`: `status.yml` is the only tracker.
- An open question you can answer from the code is not open.
- A one-file fix needs no plan: say so and stop.
- Land the plan: its own docs-only PR, merged on green (or a commit when the repo has no PR flow). "Merge the plan" means exactly this, never implementation.

Output: `✓ docs/plans/…/ (overview.md, <n> PRs, status.yml)` then `Next: /feature docs/plans/…/`.
