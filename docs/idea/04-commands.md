# 04 — The five commands

Prompts live in `prompts/commands/*.md`, embedded in the binary. A repo's own `.claude/commands/planx.md` or `feature.md` **wins** over the built-in (it carries that repo's real commands); lol appends its doctrine footer either way.

## A plain goal: no command needed
Type the goal, no slash. lol sizes it and runs the whole thing in one go:
| Size | What lol does |
|---|---|
| small (one area, a few files) | does it directly, the `/feature` way, no plan dir |
| bigger | `/planx` (fast) → the plan's own docs-only PR, merged on green (seconds: CI skips code jobs) → `/feature` on the merged plan, from `main`, through merge, deploy, live check. Same run, no stop in between. No PR flow → the plan is committed, then built |
| **an idea** ("a dashboard for my sales numbers"), in an existing repo | expands it into a short spec in `docs/idea/` (users, flows, data, done-when), researches prior art if useful, decides everything, then the bigger-goal path: plan PR → build → deploy. Up-front picks only for money or real taste |
| **an idea in an empty dir** | `/init` new project (docs, stack decision, scaffold, gate, CI, repo) → plan PR → build → deploy, all in one run |
| a question ("why is X slow?") | answers it with evidence; changes nothing unless the words ask for a change |
**The lazy path is the designed path.** Real asks are one terse, big, vague line ("add auth", "make the tests fast", "clean up this repo"). lol never asks what it means: it explores first (CLAUDE.md, README, docs, tests, CI, open issues, TODOs, `git log`), writes the inferred scope, the assumptions and done-when for the **whole** ask, picks the reasonable default for every gap, decomposes into path-disjoint slices (a hive when there are several), and reports the assumptions in the final report (`Assumed:`). One merged slice of a big ask is not done.

**It aims high.** The done-when list says what an excellent version contains (failure cases, empty states, tests, docs, the finish), not the smallest thing the line could mean, and all of it gets built. Confidence is about ability, never about results: the judge and the evidence rule stay as strict as ever, and a small fix stays small.

**It sees problems before they appear.** Before building it looks for what will break the change: other callers and readers, data in the old form, a second run, a failure halfway, huge or hostile input. It prefers the design in which the problem can't occur, tests the costly rest, and follows an odd result to its cause. In proportion to the task, and the report names only what was really found.

**It goes all the way.** Its users hand a job over and do something else, so a change ends merged, deployed where the repo deploys, and checked live, unless their words end it earlier. Independent parts are built side by side. The net is the project's own: tests, CI and an AI reviewer on its PRs. Where there are no tests or CI, the first slice of a bigger goal builds the smallest real gate; a missing reviewer is one line in the report. Two things stay strict because nobody is watching: a claim needs proof from the run, and the user's own uncommitted work is not touched.

**Ready, then hands off.** Before the first change of a bigger goal lol works back from done and checks, for real, what every step up to landing needs: tools, services, access, keys. It fixes what it can, then says in one or two lines what it will build, what is missing if anything (by name, with the step that supplies it, never asking for a secret's value) and that the dev can leave it. In `-p` it is the same check; a gap that keeps the goal from working also opens the final report. Small tasks skip it.

This is `/goal`, built in: the judge keeps it going until done ([03](03-agent-loop.md)). `/goal <text>` is accepted as an alias for muscle memory and behaves exactly like the plain text. The commands are overrides: `/planx` = only the plan (to review or hand off), `/feature` = skip planning, `/init` and `/resume` as below.

## `/planx <goal>` — plan only
Writes a plan another agent (or a later `/feature`) executes with no other context. No source edits.

```
docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/     1NN: highest committed that day + 1, else 101
  overview.md      goal · context (path:line) · scope (in/out/assumptions) · preflight · decisions · slices in order · done when (whole goal) · final gate · risks
  01-<area>.md     one per path-disjoint area: depends on · owns (file set) · files to change (path:line — what, why) · steps · gate · done when
  status.yml       the only tracker
```
- A one-line goal is the normal input: the plan writes what it means in this repo (`overview.md` § Scope: in / out / assumptions, each with the file that suggested it). Scope is never an up-front pick.
- Explore read-only first with `explore` subagents in parallel; every claim in the ask is a premise to check against code + `git log`; a disproved one goes under Risks with the `file:line`.
- **Preflight**: tools, dependencies, credentials, `gh` auth, a green default branch, services, disk/RAM are checked and fixed now, so `/feature` never stops halfway. Recorded in `overview.md` § Preflight.
- **Decisions**: every open question decided with a one-line why (`overview.md` § Decisions). Only money or real taste would go to the user: one screen of up-front picks, defaults after 60 s (planned, not built: [10](10-ui.md) § Up-front picks; today the agent takes its default and reports it).
- Slice = exclusive file set = what one subagent owns in `/feature`. Two slices needing one file are one slice.
- Reference, never paste code. Fragments, tables. No checkboxes in `.md`.
- `status.yml`: `plan, title, status, owner, worked_by, percent, current_focus, slices[], evidence[], works[], tried_failed[], deviations[], next_step, last_updated`.
- Skip for a one-file fix: say so and do nothing.

## `/feature <goal>` — idea to merged, never stops early
`/feature` = Claude Code's `/feature` + `/goal`. There is no separate `/goal`.

1. **Explore, then restate**: read the repo first, then restate the goal in one line, write scope + assumptions, and a **done-when** list for an excellent version of the whole ask that the judge will check (verifiable: a command, a test, a URL, a merged PR). Never a clarifying question.
2. **Work the plan**: a plan dir (from `/planx`) already carries the preflight, the decisions and the slices; `/feature` executes it and resumes from `status.yml` `next_step`. A bare idea → a few-line inline plan, then go. A 1-minute re-check that the plan's preflight still holds; anything broken since → fixed by the agent.
3. **Distrust the paperwork.** A plan path or status.yml in the prompt → check it against the code and `git log` first; say which claims were false; fix the doc in the same change. Resume from `next_step`.
4. **Diagnose** bugs to root cause before editing: reproduce, name the mechanism, then fix.
5. **Slice** into path-disjoint sets; small → do it with one worker; big → hive ([05](05-subagents.md)).
6. **Build primitive-first**, failing test first.
7. **Gate**: the repo's own check (`bin/check`, `make check`, `bun run verify`, `cargo test`…, discovered from CLAUDE.md/README/CI config), wrapped in the heavy queue ([06](06-worktrees-and-queues.md)). Red → fix the cause; never loosen a lint rule, skip a test, or narrow the gate.
8. **Fresh pass** on the diff: first against the request (what is missing, where does it break; a big change gets a `review` agent that sees the request and the diff, not a summary), then clean-up: debug prints, dead code, tests of the framework, stray files.
9. **Ship**: branch, commit, push, one PR (big PRs fine; one area per PR), watch CI, fix red, merge on green when the repo allows it. No git remote/PR flow → stop at a commit.
10. **Re-check** the original symptom after merge; leave docs and status.yml true.
11. **Next slice** until every done-when item is met, then **report**: changed · verified (commands run) · PR/merge · assumed · deferred + why (never omitted).

Scope comes from the words: "draft", "no PR", "don't push", "just the plan" end the run there.
The one stop: anything that spends money. Everything else: decide, record the decision in the PR body, continue.

## `/init [idea]` — make any repo agent-ready
Detects which case it is.

### New project (empty dir, or only an idea)
From the idea (argument + any pasted text), after researching prior art (clone 2-5 related repos into `./tmp/lol/clones/`, distill):
```
README.md            what · why · status · quick start (even if "nothing runs yet")
CLAUDE.md            response rules · rules table · map · commands · status line
AGENTS.md -> CLAUDE.md
docs/README.md       index of every doc
docs/idea/README.md  index
docs/idea/NN-*.md    thesis, users+flows, architecture, data model, surfaces, risks, roadmap, inspirations…
docs/decisions/      one record per one-way door (stack, naming, licence)
docs/plans/          empty, .gitkeep
.claude/commands/planx.md, feature.md   adapted to this repo's real gate
.gitignore .editorconfig LICENSE(MIT unless told)   tmp/ ignored
```
Then `git init`, first commit. (`gh repo create --private` only when the idea or the user asks for a repo.)

### Existing project
Claude Code's `/init`, done properly: read the tree, build files, CI config, test layout, recent `git log`; then write or **update** (never clobber):
- `CLAUDE.md`: stack + versions, exact commands (setup/dev/test/lint/gate), layout map, conventions observed in code, preventive rules (bugs an agent would write without the rule), status. Under ~200 lines; index, don't inline.
- `AGENTS.md` symlink if absent.
- `.claude/commands/planx.md`, `feature.md` with the repo's real gate command.
- `docs/idea/` only when the repo has no design docs and the code shows a non-obvious design worth recording.
- `tmp/` in `.gitignore`.
Existing `.claude/` content is kept; lol merges, and reports what it added or changed.

## `/resume [1-4]` — back to where it was
Sessions are kept per repo, latest 4 ([07](07-storage.md)). `/resume` (or `lol -r`) shows them, newest first; `/resume` leaves out the one you are in:
```
1  12 min ago    /feature backups to 3 clouds    stopped · 1.2M tok
2  3 h ago       /planx pricing page             done · 310k tok
3  yesterday     fix flaky auth test             done · 95k tok
```
Planned: progress, PRs and the plan's name per row.
Pick by number (`/resume 1`, `lol -r 1`), arrows + Enter, or `lol -c` for the newest.
- Restores the full history (compacted as stored, pictures left out), the model, the todo list and the `/undo` steps. An open PR is re-read with `pr {}`; background commands ended with the lol that ran them.
- **An unfinished `/feature` continues by itself**: goal, done-when list and the judge's last gaps are re-injected; the run re-checks the workspace (`git status`, `pr {}`, `status.yml`) before acting, since the world may have moved (distrust the paperwork); then the loop runs until done. No "continue" needed. The same holds for a plain goal. Two cases wait for a line instead: a run you paused with Esc, and one that a cap (`--max-cost`, `--max-turns`) stopped. A plain line then goes on with the same goal, and is added to it (the judge reads the goal, not the conversation); `/goal`, another command or a skill replaces it.
- The picker shows how a session ended: `done`, `paused`, or `stopped: <why>`.
- A finished session resumes as a plain conversation with all its context.

## `/model [ref]` — pick once, every role follows
`/model` opens a fuzzy picker: profile → provider → model (or type a name: `/model opus`, `/model glm 5.4`). The choice is the persistent default (`lol.db`; `config.toml` holds only providers), and it applies between turns: `/model` while a run works says so and changes nothing.

**Today every role (main, worker, explore, compact, judge, review) runs on the model you picked**, so the cost is predictable; your words change roles (§ Dynamic below).

**Planned, not built: auto staff.** lol will pick the subagents' models from what your profile serves, under a price limit, so a judge never surprises you with the bill:
| Role | Planned auto pick |
|---|---|
| `main` | your `/model` choice |
| `worker` | the main model (best quality for code that ships) |
| `explore`, `compact`, pulse | the cheapest catalog model in the same profile with tool calling and ≥ 128k context |
| `judge`, `review` | a capable model from a **different family** than `main` when one exists (independent read), else `main` |
- The main agent may still route one task elsewhere (`task {model}`): a hard diagnosis to the strongest model, a bulk sweep to the cheap one. It says why in one line.
- Never crosses profiles: a work `/model` never spends a personal account.
- `/model` with no catalog (no `/v1/models` on the endpoint) → every role uses the chosen model.

### Dynamic: say it in words, per command
How words map to roles:
| You say | Main (orchestrator) | Workers / subagents | Judge, explore |
|---|---|---|---|
| "using X" / "with X" | **stays your default** | X | unchanged |
| "just X" / "only X" | X | X | X |
| "X orchestrates" / "main X" / "X plans" | X | unchanged | unchanged |
| "X for explore" / "X judges" | unchanged | unchanged | that role = X |
The orchestrator is the one model you chose with `/model`; a plain "using X" never silently swaps it.

**When a change takes hold.** Subagents started after it use it at once. The main agent, the command's judge and the compactor cannot switch while a command runs: a session or persisted change moves them from your next message, a command-scoped one never does, and `set_models` answers with what did not switch and names `/model`.

Model choices in plain words apply to **that command only**, unless the words say "from now on" / "always" (then the main model persists like `/model`; the other roles last until lol exits). lol resolves names against the catalog of the profile in use ([15 § 5](15-contracts.md) `set_models`).

Worked example, **as planned with auto staff** (one router, two upstreams behind it). Today `/model opus` puts every role on opus, "just opus" leaves the main agent, judge and compactor on the session's model, and the last line lasts until lol exits:
```
$ lol
/model opus                       → work/mar/claude-opus-5-5 (persisted)
                                    auto staff from mar's catalog: explore/compact = glm-5-air (z.ai via mar),
                                    judge = glm-5.4 (z.ai via mar, other family), worker = opus
/planx with just opus: rate limits for the public API
                                  → this /planx only: every role = opus (no cheap explorers, opus judges)
/feature docs/plans/…/101-rate-limits/
                                  → back to the auto staff: opus main + workers, GLM explore + judge
/feature do this plan docs/plans/…/101-rate-limits/ using glm 5.4
                                  → this run: orchestrator = opus (the default), workers = glm-5.4 (z.ai via mar),
                                    explore/judge = auto staff
from now on use kimi k3 for explore
                                  → persisted: explore = kimi-k3 (wherever the catalog serves it)
```
The status line always shows the live staff (`opus + glm`), and each subagent row in the agent panel shows its model, so nothing is hidden.

## Limits
`/feature` merges only when the forge lets it (required checks, reviews). A protection refusal is a signal to fix (the failing check, the missing review), not to bypass: only the user's explicit ask waives anything, and only the review of a bot that never came, said in the report ([decision 007](../decisions/007-admin-merge-opt-in.md)). Otherwise a refused merge is reported as blocked.
