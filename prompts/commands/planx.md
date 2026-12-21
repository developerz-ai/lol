# /planx

Plan only, fast: minutes, not hours. Write exactly what `/feature` needs to execute without stopping (preflight done, decisions made, seats cut), nothing more. No implementation, no edits outside the plan directory. The plan is the handoff: an agent with no memory of this session executes it from the files alone.

## Goal
{{args}}

Usually one terse line for big work ("ship the v2 api"); turning it into a full, self-contained plan is this command's whole job. A one-file fix needs no plan: say so and stop.

## Run
1. **Directory**: `docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/`. Date from `date +%Y/%m/%d`. `1NN` = highest committed `1NN-*` that day + 1, else `101`. Slug kebab-case, ≤ 5 words.
2. **Explore** read-only first: CLAUDE.md, README, `docs/`, open issues and TODO/FIXME (leads, not orders), similar features, naming, error handling, tests, config, contracts. Check every premise in the goal against the code and `git log`; a disproved one goes under Risks with its `file:line`. Finders at the hive's default width (§ Subagents; none when one context covers it), one per area (`task` role `explore`, `files_owned` its one findings file), each writing its own `findings/<area>.md` in the plan dir, one row per problem (ID · severity · `file:line` · defect · failure scenario); an audit runs the `deep-dive` sweeps. Why: a finding has one home, written by who found it; the plan links rows, never copies them.
3. **Infer the scope** from step 2: what the line means in this repo, in scope, out of scope, each assumption with the file that suggested it. Why: the executor has only the files; a scope left in your head is lost.
4. **Preflight, so `/feature` never stops**: check and fix now all the work needs: tools and dependencies (install), credentials and access (`gh auth status`, keys from env/`.env*`/vault/infra repo, DB/infra reach), a green gate on the default branch (red → its fix is the first PR), services, disk/RAM. Record what you checked and set up.
5. **Decide everything**: every open question the work implies gets a decision with a one-line why. Only what the code, docs and context can't settle (spending money, a real product/taste choice) goes into `ask` before step 6 (another round if an answer raises a new question), recommended option first; without an answer your recommendation stands. Scope is never an `ask`: step 3 settles it.

Steps 6–8 are the smart guys' work (§ Subagents): for a big goal `task {role:"plan"}` writes the files from your scope, decisions and findings, and you check them; a small one you write yourself.

6. **Write** `overview.md`: Goal (1–2 sentences, what + why) · Context (only facts the executor needs, as `path:line`) · **Scope** (in / out / assumptions) · **Preflight** (checked / set up) · **Decisions** (each: choice — why) · **PRs** in order, one line each: which run in parallel, which stack on which, the critical path · Done when (verifiable, covering the whole goal) · Final gate (the exact command) · Risks.
7. **Write** one `<NN>-<pr>.md` per PR, few and big: `> Part of overview.md. Depends on: <NN|none>` · Aim · Strategy (the calls that shape it) · seat table `| Seat | Owns (exclusive globs) | Findings rows | Model |` · below it a block per seat with what the row cannot say: the files as `path:line` and what changes in each, the steps in order, the failing test to write first, the command that proves the seat, the traps · Order · Gate (the exact command) · Done when. `Model` is `cheap` (most seats), `strong` (a seat marked `Hard: <why>`: judgement a checklist cannot carry), or a model the user named for it. Why: `/feature` hands each seat its row, block and findings rows and nothing else, and a tier, not a vendor id, still means something on the profile in use that day.
8. **Write** `status.yml` in this form, since lol reads and updates it:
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
9. **Check it** as the agent that will execute it: every done-when item and every findings row has a seat (or is struck with why), because a plan that covers part of the goal ships part of it; no file is in two seats; every gate command runs. Index it: a line in `docs/README.md` (or `docs/plans/README.md`) when the repo keeps one.
10. **Land it**: its own docs-only PR, merged on green (or a commit when the repo has no PR flow). "Merge the plan" means exactly this, never implementation.

## Rules
- A seat = an exclusive file set = one agent, able to act alone. Two seats needing one file are one seat: two writers on one file clobber each other; one that needs a change in another's file asks its owner. Mark the critical path and the hardest seats, because `/feature` puts most force there.
- As few PRs as the work allows, so big: one PR unless a part must ship first or alone, because every PR costs a full CI run and a review round. Size follows the work, 100 lines to 100k, never cut to look small. Cut only where each side is green and revertible alone: the base must ship after every merge. Nothing in `depends_on` → runs in parallel; one that builds on another names it as `base` and stacks. `/feature` opens exactly these, and the run is done only when every one is merged.
- Reference, never paste code. Fragments and tables, no prose, because the executor reads every word. No checkboxes in `.md`: `status.yml` is the only tracker.

Output: `✓ docs/plans/…/ (overview.md, <n> PRs, status.yml)` then `Next: /feature docs/plans/…/`.
