# 04 — Commands

Prompts live in `prompts/commands/*.md`, embedded in the binary. lol's own commands are **never overridden**: `/feature`, `/planx`, `/goal` and `/init` are always the built-in. A repo's own `.claude/commands/feature.md` or `planx.md` (any command file named like one of lol's commands, housekeeping included) is reached as `/lfeature`, `/lplanx`, `l` for local, and gets lol's doctrine footer (`/lfeature` and `/lgoal` are judged). `/init` does not write them: the repo's gate goes in `CLAUDE.md`, which the built-in reads.

## A plain line: a message
Text without a command is what it is in any coding agent: lol answers it, or does what it says, and stops when the model ends its turn ([decision 027](../decisions/027-plain-line-is-a-message.md)).
- No judge, no done-when list, no plan, no agents for what one context holds. It commits, pushes or opens a PR when the line or the repo's own rules ask for it. "Commit this" takes what you changed, as it is: what it lacks, and what was left out of it, lol names and does not add.
- How the work is done is the same as in a run: it reads before it writes, finds the cause, runs the check that proves the change, and keeps its hands off your data and your uncommitted work.
- It may ask at any time, in words or with a screen of picks. A question at the end of a reply is answered by your next line.
- Esc stops it; what you type next is the next message. It is never taken up by itself, at `lol -c` neither.
- While a run (`/goal`, `/feature`) works or is paused, a plain line belongs to that run.
- `lol "<text>"` opens the prompt with such a line. **`lol -p "<text>"` is a goal**, as nobody is there to say "go on".

## `/goal <text>` — one line to done
lol sizes it and runs the whole thing in one go:
| Size | What lol does |
|---|---|
| small (one PR, about ten files or fewer that it can name) | does it directly, the `/feature` way, no plan dir, no agents |
| one PR, more files than that | cuts it by file set and gives it to workers ([05](05-subagents.md)), no plan dir |
| several PRs, or hours of work | `/planx` (fast) → the plan's own docs-only PR, merged on green (seconds: CI skips code jobs) → `/feature` on the merged plan, from `main`, through merge, deploy, live check. Same run, no stop in between. No PR flow → the plan is committed, then built |
| **an idea** ("a dashboard for my sales numbers"), in an existing repo | expands it into a short spec in `docs/idea/` (users, flows, data, done-when), researches prior art if useful, decides everything, then the bigger-goal path: plan PR → build → deploy. Up-front picks only for what the repo can't answer ([10](10-ui.md)) |
| **an idea in an empty dir** | `/init` new project (docs, stack decision, walking skeleton, gate, CI) → plan PR → build → deploy, all in one run |
| a question ("why is X slow?") | answers it with evidence; changes nothing unless the words ask for a change |
| what is there already ("add an option so it stops after n seconds", and there is one) | says how to use it, with the call that shows it, and changes nothing; its flaws stand under `Next` |
**The lazy path is the designed path.** Real asks are one terse, big, vague line ("add auth", "make the tests fast", "clean up this repo"). lol never asks what it means, only, before its first change, what nobody but the dev can settle (as many rounds as the answers raise; without a user at the keyboard it does and commits what needs no answer, then stops with exit 4, [decision 017](../decisions/017-ask-at-the-start.md)), and then says they can leave it: it explores first (CLAUDE.md, README, docs, tests, CI, open issues, TODOs, `git log`), writes the inferred scope, the assumptions and done-when for the **whole** ask, picks the reasonable default for every gap, decomposes into path-disjoint slices (a hive when there are several), and reports the assumptions in the final report (`Assumed:`). One merged slice of a big ask is not done.

The judge keeps it going until done ([03](03-agent-loop.md)). The other commands choose the path themselves: `/planx` = only the plan (to review or hand off), `/feature` = skip planning, `/init` and `/resume` as below.

## `/planx <goal>` — plan only
Writes a plan another agent (or a later `/feature`) executes with no other context. No source edits. Alone it is refused: lol asks for a goal and starts nothing.

```
docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/     1NN: highest committed that day + 1, else 101
  overview.md      goal · context (path:line) · scope (in/out/assumptions) · preflight · decisions · PRs in order · done when (whole goal) · final gate · risks
  findings/        one file per explorer: one row per problem; the plan links rows, never copies them
  01-<pr>.md       one per PR, few and big: depends on · aim · strategy · seat table (seat, owned files, findings rows, model) · a block per seat (files as path:line, steps, failing test, proof, traps) · order · gate · done when
  status.yml       the only tracker
```
- A one-line goal is the normal input: the plan writes what it means in this repo (`overview.md` § Scope: in / out / assumptions, each with the file that suggested it). Scope is never an up-front pick.
- Explore read-only first with `explore` subagents in parallel; every claim in the ask is a premise to check against code + `git log`; a disproved one goes under Risks with the `file:line`.
- **Preflight**: tools, dependencies, credentials, `gh` auth, a green default branch, services, disk/RAM are checked and fixed now, so `/feature` never stops halfway. Recorded in `overview.md` § Preflight.
- **Decisions**: every open question decided with a one-line why (`overview.md` § Decisions). Only money, access or real taste goes to the user: up-front picks before the first change, defaults after 60 s ([10](10-ui.md) § Up-front picks).
- Seat = exclusive file set = what one subagent owns in `/feature`, which hands it its row, its block and its findings rows and nothing else. Two seats needing one file are one seat.
- Checked before it lands, as the agent that will execute it: every done-when item and findings row has a seat, no file is in two, every gate command runs.
- Reference, never paste code. Fragments, tables. No checkboxes in `.md`.
- `status.yml`: `plan, title, status, created_by, owner, worked_by, percent, current_focus, slices[], prs[], evidence[], works[], tried_failed[], deviations[], next_step, last_updated`. `prs[]` is one line per PR (number, state, ci, head, merged_at, review; the plan adds id, slices, base, depends_on, gate, size, split).
- lol keeps the mechanical fields true itself, on each PR event and judge round (`app/plan_status.cpp`): slice status and percent from the todo items that name the slice file, `percent`, `status`, `prs[]` from the run's PR ledger, `evidence[]` from the proof commands, `last_updated`. A merged PR stays merged, a slice is named by its whole file name, and a plan that was `complete` is `in_progress` again while a PR of it is open. The model writes only the prose: `current_focus`, `works`, `tried_failed`, `deviations`, `next_step`, a PR's split rule.
- Skip for a one-file fix: say so and do nothing.

## `/feature <goal>` — idea to merged, never stops early
A `/goal` that starts at the build: no sizing, no plan of its own. Alone it builds the plan this session wrote and has not built; with none it is refused as `/planx` is.

1. **Explore, then restate**: read the repo first, then restate the goal in one line, write scope + assumptions, and a **done-when** list for the whole ask that the judge will check (verifiable: a command, a test, a URL, a merged PR). Never a question about scope.
2. **Work the plan**: a plan dir (from `/planx`) already carries the preflight, the decisions and the slices; `/feature` executes it and resumes from `status.yml` `next_step`. A bare idea → a few-line inline plan, then go. A 1-minute re-check that the plan's preflight still holds; anything broken since → fixed by the agent.
3. **Distrust the paperwork.** A plan path or status.yml in the prompt → check it against the code and `git log` first; say which claims were false; fix the doc in the same change. Resume from `next_step`.
4. **Diagnose** bugs to root cause before editing: reproduce, name the mechanism, then fix.
5. **Slice** into path-disjoint sets; it fits one context → main does it; else a hive ([05](05-subagents.md)).
6. **Build primitive-first**, failing test first.
7. **Gate**: the repo's own check (`bin/check`, `make check`, `bun run verify`, `cargo test`…, discovered from CLAUDE.md/README/CI config), wrapped in the heavy queue ([06](06-worktrees-and-queues.md)). Red → fix the cause; never loosen a lint rule, skip a test, or narrow the gate.
8. **Clean-up pass** after each slice, by main, reading its diff as a stranger: debug prints, dead code, tests of the framework, stray files. A `review` agent only for a risky change.
9. **Ship**: branch, commit, push, one PR (its size follows the work; cut only where each side is green and revertible alone), watch CI, fix red, merge on green when the repo allows it. No git remote/PR flow → stop at a commit.
10. **Re-check** the original symptom after merge; leave docs and status.yml true.
11. **Next slice** until every done-when item is met, then **report**: changed · verified (commands run) · PRs · assumed · deferred + why (never omitted) · next.

Scope comes from the words: "draft", "no PR", "don't push", "just the plan" end the run there.
The one stop: anything that spends money. Everything else: decide, record the decision in the PR body, continue.

## `/init [idea]` — make any repo agent-ready
Detects which case it is.

### New project (empty dir, or only an idea)
From the idea (argument + any pasted text), after researching prior art when the idea is not routine (2-5 related repos cloned into the scratch directory, distilled):
```
README.md            what · why · status · quick start (the skeleton's command)
CLAUDE.md            response rules · rules table · map · commands · status line
AGENTS.md -> CLAUDE.md
docs/README.md       index of every doc
docs/idea/README.md  index
docs/idea/NN-*.md    thesis, users+flows, architecture, data model, surfaces, risks, roadmap, inspirations…
docs/decisions/      one record per one-way door (stack, naming, licence)
docs/plans/          empty, .gitkeep
bin/setup bin/dev bin/check   a walking skeleton: the one flow end to end, one test, CI runs bin/check
.gitignore .editorconfig LICENSE(MIT unless told)   tmp/ ignored
```
Then `git init`, first commit. (`gh repo create --private` only when the idea or the user asks for a repo.)

### Existing project
Claude Code's `/init`, done properly: read the tree, build files, CI config, test layout, recent `git log`; then write or **update** (never clobber):
- `CLAUDE.md`: stack + versions, exact commands (setup/dev/test/lint/gate), layout map, conventions observed in code, preventive rules (bugs an agent would write without the rule), status. Under ~200 lines; index, don't inline.
- `AGENTS.md` symlink if absent.
- One gate command: the repo's own named, else a `bin/check` around its real lint, typecheck and test. Its line stands under `## Commands` and ends in `# the gate`: there lol reads which command is heavy whatever its name ([15 § 8](15-contracts.md)), and which check a PR shows first.
- `docs/plans/`; `tmp/` and `.claude/worktrees/` in `.gitignore`, for teammates without lol; no other run touches it for lol's own state ([09](09-hygiene.md)).
- No `planx.md` or `feature.md` of its own: lol's are built in, and such a file is `/lplanx` or `/lfeature` beside them.
Existing `.claude/` content is kept; lol merges, and reports what it added or changed.

## `/resume [n]` — back to where it was
Sessions are kept per repo: every one of the last 7 days, then the latest 4 ([07](07-storage.md)). `/resume` (or `lol -r`) shows them, newest first; `/resume` leaves out the one you are in:
```
1  12 min ago    /feature backups to 3 clouds    stopped · 7/12 · 1.2M tok · PRs 2/3 · 101-backups
2  3 h ago       /planx pricing page             done · 310k tok
3  yesterday     fix flaky auth test             done · 95k tok
```
Behind how it ended: the todo list (`7/12`, without dropped items; nothing when all of a `done` one is), the tokens and, while a run is unfinished, its PRs (merged / all) and its plan's directory. What lol cannot read is left out. A narrow window drops the plan first, then the titles' ends, the PRs, the tokens, under about 50 columns the progress.

Pick by number (`/resume 1`, `lol -r 1`), arrows + Enter, or `lol -c` for the newest. `lol --resume=id:83` takes exactly that session, which a script or a printed command needs: the other two mean another one as soon as something else runs here. Typing searches whole titles and what you typed in each session. The sessions of a directory that is gone are named with their `--resume=id:`.
- Restores the full history (compacted as stored, pictures left out), the model and the todo list (every item's status, PR, reason and needs). An open PR is re-read with `pr {}`; background commands ended with the lol that ran them.
- **An unfinished run (`/goal`, `/feature`, any other command) continues by itself**: goal, done-when list and the judge's last gaps are re-injected; the run re-checks the workspace (`git status`, `pr {}`, `status.yml`) before acting, since the world may have moved (distrust the paperwork); then the loop runs until done. No "continue" needed. A plain line that was cut off is not taken up: the conversation is there, and lol waits for you. Three cases wait for a line instead: a run you paused with Esc, one that a cap (`--max-cost`, `--max-turns`) stopped, and one that stopped to ask you something. A plain line then goes on with the same goal, and is added to it (the judge reads the goal, not the conversation); `/goal`, another command or a skill replaces it.
- **The last report of a run is about all of it**, however often it stopped: the files changed, tokens, cost, checks, time at work (not the hours it lay stopped) and PRs of every lol that worked on it.
  - *The same run*: it goes on by itself, or a plain line is added to it. *A new one*: whatever is asked once it is done, and `/goal`, a command or a skill at any time. A new run counts from zero, in the same session too. A run on background news beside an open one counts for that one.
  - *Tokens and cost* are the sum of the session's `usage` rows since the run began, so a `kill -9` loses no reply that was billed. *Files* and *checks* are what the agents' calls reported, kept with the run ([07](07-storage.md)), and not what git sees changed since its start: in a dirty tree, or after a pull, that would name the work of others. A check from before a stop shows as `not known whether it still holds`, until it is run again.
  - *What nobody knows is said, never shown as zero*: a row `unknown` for what an older lol did without keeping it, and for what was changed and checked in the last moments before a `kill -9` or a power cut (its cost then reads `~$1.23`: a reply in flight was never billed to lol).
  - *`--max-cost` counts from the start of each lol*: it is the cap of the command you type, and a `next:` line that repeats it would else stop at once. So that it is never passed unseen, a run taken up under it says what it cost before and how much more the cap allows (stderr, and a `notice` event in `--json`).
- **The status line goes on where it was**: the time the run has worked, and the session's tokens and cost, those of the `/resume` list. They are read from `lol.db` once, when the session is opened, so nothing is asked while the line is drawn. `--json` tells programs this lol's share ([10](10-ui.md) § Status line).
- The picker shows how a session ended: `done`, `paused`, `stopped: <why>`, `stopped: cut off` when no lol wrote its end (a kill, a power cut), or `active` while another lol works in it.
- A finished session resumes as a plain conversation with all its context.

## `/effort [auto | off | low | medium | high | xhigh | max]` — how much it thinks
lol picks the thinking by model and role ([02](02-providers-and-profiles.md) § Reasoning). `/effort high` is for the hard part, `/effort low` for routine edits: it holds for main and the workers from their next request on, a run in flight included, until lol exits, and stands beside the model under the prompt (`gpt-6.2-sol (high)`). `auto` is lol's pick again. Alone it is a slider, ←/→ and Enter, that says which level is the default here:
```
 Effort · gpt-6.2-sol
   Faster                                       Smarter
   ─▲──────────────────────────────────────────────────
   auto    off    low    medium    high    xhigh    max
   the default: low on gpt-6.2-sol, more for judges
 ←/→ choose · Enter takes it · Esc leaves it
```
The slider has the levels this model really has ([02](02-providers-and-profiles.md) § Reasoning): Claude and GPT up to `max`, others stop earlier; where nobody says, `low`, `medium`, `high`. Typed, any level is taken: one the model lacks above `high` is sent as the most it has, and lol says so. `xhigh` and `max` are slow and dear, so lol never picks them. A level goes only to a model whose provider or the public catalog says that it can think; for another one lol says that none is sent. Judge, plan and review keep at least their own level and get `high` at most, and what main chose for one subagent wins ([decision 025](../decisions/025-effort.md)).

## `/model [ref]` — pick once, every role follows
`/model` first lists whose accounts there are, over all profiles, each with how it stands now and what is left of it; Enter opens the models of one, Esc goes back, and typing searches every model at once (or type a name: `/model opus`, `/model glm 5.4`). The models stand in blocks by whose accounts serve them and how that is paid (subscriptions, API, free), under how each source stands now, families together, each with its context, price and capability score; what is typed searches them ([10 § The model list](10-ui.md)). The choice is the persistent default (`lol.db`; `config.toml` holds providers, `[fallback]` and `[search]`), and it applies between turns: `/model` while a run works says so and changes nothing.

**`main` is what you picked, always.** The other roles run on it too, unless your words name a model for one. By default lol picks them from the same profile, by capability and price (auto staff, below): main is the boss, the plan role gets the strongest model, workers a cheap capable one; one model in the profile, no list, or no price for main → every role runs on main.

### Auto staff: a smart plan, cheap code, a strong check
For a bigger goal lol plans with the smartest model, codes with the cheapest one that is good enough, and has the work checked by a strong model of another family. Small tasks stay on main: no planner, no staff.

**On by default** (owner, 2026-12-20: "main = boss, plan = smart guys, feature = workers"); `LOL_AUTO_STAFF=0` keeps every role on main. Without Epoch's index prices stand for strength; for a main that the index does not know, its price does (below). The one measured comparison so far (one task, 2026-12): auto staff passed it at $1.75 in 30 min; Claude Fable alone at $1.02 in 3 min; GLM alone at $0.76 in 16 min: the default is the owner's call, the A/B is still owed ([00 § Limits](00-thesis.md)).

**Capability** is the [Epoch Capabilities Index](https://epoch.ai/benchmarks) (Epoch AI, CC BY 4.0; [decision 012](../decisions/012-auto-staff-on-an-open-index.md)). It says how capable a model is in general, not how well it codes. Two models are equal when each score lies inside the other's interval. "Top" is the best score in the index of a model that anybody can call: one that Epoch lists with limited access, unreleased or without an API sets no floor for the others (GPT-Ada, 2026-12-21, pushed each floor up by 1.2 points and GPT-6.1 Terra out of the judges).
**Price** is $ per million tokens at the mix lol's runs have: 94 % cached reads, 4 % input, 2 % output, so a cheap input price with a dear cache does not look cheap. An unknown cache price counts as the input price.

| Role | Auto pick |
|---|---|
| `main` | your `/model` choice |
| `plan` | equal to the best in the profile that costs at most 50 times main's price, also when that is above main; of those main itself, then main's family, then the cheapest |
| `worker`, `explore`, `compact`, pulse | the cheapest within 20 points of top, and never dearer than main. Main keeps the role when it clears that floor and the pick would not save 40 % |
| `judge`, `review` | the cheapest within 10 points of top from another family than the models that did the work; none → main |

- **Main on a subscription** → only models that are paid for too, or free, are picked: a model billed by the token, as a router's OpenRouter account serves them, waits for your words.
- **Never picked**: no score (where main has one), no price, no tool calling, less than 128k context, a `:variant`, a `~latest` alias, free, preview, beta, deprecated or expiring, and any model that says it uses what is sent to it (the cheap "contributor" tiers). On OpenRouter such requests also carry `data_collection: "deny"`. Other gateways publish nothing about this: there lol only knows the name and the description.
- `compact` also needs main's context window, and its input price must be under main's cached one: summing up on main reads main's cache.
- **A main without a score** (69 of the 109 priced models that came to OpenRouter from September to December 2026, `:variants` aside: Epoch scores a model later, or never) → the others are picked by their scores all the same, and main's price stands for its strength: the best plans when it is dearer than main (else main does), the worker is the cheapest good enough that is cheaper, main judges and sums up. Prices alone decided before: the dearest model of the list planned, GPT-5.5 Pro, weaker than GPT-6.1 Terra, at 11 to 6,400 times main's price.
- **No index, or no score for anything in the profile** → the dearest within ten times main's price plans, the cheapest under $1/M input works. A price alone is no reason to pay more.
- **Why at most 50 times main's price**: nobody should pay a hundred times main's price for a plan they did not ask for. The best model costs 31 times Claude Haiku 5.5 or GPT-6 Luna and 40 times DeepSeek V4.1 Flash, so these keep it; 102 of those 109 mains do. The other seven cost under $0.014 per million tokens and get the best below the line. GPT-6.3 Astra, 62 times Luna's price, no longer plans for it: GPT-6.1 Terra does, at 8 times. A main that costs nothing plans itself. Your own words name any model.
- **Why 20 points for a worker**: the floor was 15 points, and the best score rose from 175 to 176.5 in two weeks while the cheap models stood still at 157 to 160. That alone moved the work from Claude Haiku 5.5 to Claude Sonnet 5.6, at 16 times the price. Cheap models do this work by design: main and the judge check it, and a worker that fails climbs.
- **Main under the floor and nothing cheaper is good enough** → main codes, and only slices specified down to files, steps and checks.
- **Escalation per slice**: a worker that has failed its check twice goes on on the planner's model, with the findings so far. The judge is then picked again, from another family than that one. A round failed when its report was `partial` or said no status, or claimed a pass that no run of its own backs, or when by the next follow-up a test or a build of main's had come out red, or a reviewer had found something, in a file of its set or its worktree: what names no file of its own is not held against it. Another model that main itself names for the slice starts anew: it has two failed checks of its own before the planner's model takes over. New work for a worker whose last slice was done is no failure, nor is an end that says nothing of the model (`blocked` by a key or a collision, an Esc, a provider that is gone): a cheap worker given its third slice went to the dearest model, and the user read that it had failed twice.
- **Per job**: main staffs each job by what it needs, with `task {model}`: mechanical work on the cheapest that will do, an everyday slice on the worker, a hard one (design, concurrency, a bug that survived a try) on a step up, the top of the list only where a miss costs more than its price.
  - Main sees a short list, not the catalog: capability and price against its own. It is a ladder, cheapest first: the cheapest that is good enough (within 20 points of top, or as good as main), then only clear steps up (neither score inside the other's interval), and nothing that is dearer than main and no better; a step the next one beats for less than half as much again is left out. No step between main's price and ten times it → the cheapest there that is clearly better than main joins (without a score of main's: the cheapest good enough). At most six.
  - The ladder ends with the first step beyond ten times main's price. Words did not hold the cost: shown the strongest model at 40 times its own price, a cheap main put the hard job there nearly every time, "only where a miss costs more than its price" or not. What a step up cannot do still reaches the planner's model by itself (escalation, above).
  - **A model far dearer than main is never main's own idea.** Off the list, a cheap main still read the planner's name on its staff line and gave it each hard job. So `task {model}` with one that costs more than ten times main's price, or that is billed by the token beside a main on a subscription, holds only when you named it, its family or its vendor in a line you typed (also before a resume; lol's own pages, a file you attach, what you pipe in beside your words, `CLAUDE.md` and `.claude/` name no model), when your words or a role file gave it a role, or when it is on the list. Else the top of the list does the job (no list: main), and the answer says so with the price. A plan's `strong` seat is no such idea: `task {model: "strong"}` ([05](05-subagents.md) § Roles → models).
  - **The price is in sight.** Main's staff line has the planner's beside its name (`plan claude-fable-5.2 (40x)`), and you get one line as the first agent runs on a model that dear, whoever chose it: `worker:src/net runs on claude-fable-5.2: 40x main's price`.
  - No score for any of them → prices alone: the cheapest, the one nearest to three times main's price, the dearest within ten times it. Beyond that a price alone is no reason to pay it.
  - Beside a main that costs nothing (a free model) the list says dollars per million tokens, at lol's mix.
  - The list is there also when every role runs on main (one vendor, or nothing cheap enough to code), and it is fixed for the session, so the prompt cache holds.
- **Spending above main** is bounded: $1.00 for the plan, $2.00 a run for plan, judge and escalations together. Planned: once the plan has landed, at most half of what the run is expected to cost, and a line that says that cost. `--max-cost` lowers them (a quarter of the cap for the plan, half for all of it) and counts everything; so do the limits themselves: a reply that was cut off or asked for again is billed, too. The limit is checked between replies, so one reply can pass it. At a limit main goes on with that job, and one line says so. Who plans is said up front: `planning with X (at most $1.00), coding with Y`.
- **Picks that are late** (a first use, a slow model list) hold no run: they are asked for as the session opens, a run waits at most 1 s for them and starts on main alone. When they come, main is told at its next step who does what, and what it hands out from then on goes to them.
- **A pick that fails** (404, no tool calling, three malformed calls in a row) is out for the session, its role goes on with main, and one notice says so. One that refuses the content of a request stays picked, and no other model is asked in its place ([15 § 2](15-contracts.md)): who refused is not sent it again while the conversation holds it, nor is main in a pick's place (one that is down, not served or over its limit) once main refused it. A request that no longer holds it (the output left out, a summary) is asked as before.
- **A pick whose provider is down** (5xx, 429, no connection after the quick tries), or whose account is refused (its key, no credit left, too little for the dearer model), is not waited for: main answers that call, and the pick is asked again on the next one. Main itself is waited for ([15 § 2](15-contracts.md)).
- **Who did what**: each agent row shows its model; a run that used several ends with a line `models: claude-fable-5.2 $0.62 · glm-5.4 $0.41`, plus `· N failover(s)` when a model stood in for another ([02](02-providers-and-profiles.md)); `/model` shows the staff: lol's picks (`staff: plan P · worker W · explore E · judge …`) while they hold for main, else `staff: every role on X`, or `staff: main X · worker Y · judge Z` with only the roles that differ.
- **Off**: "just opus". With "from now on" it is remembered until you pick a model with `/model`.
- Order of precedence: your words (a model or a list, § Dynamic), then `model:` in a command or role file, then a plan seat's `Model` cell ([05](05-subagents.md)), then auto staff. Auto staff never crosses profiles: a work `/model` never spends a personal account. Your words may ("workers gpt from personal", [02](02-providers-and-profiles.md) § Mixing).

What it picks, worked out on the lists of 2027-01-01 (score; $ per million tokens at lol's mix), and what v1.17.1 picked on the same lists:
| Profile, main | plan | worker, explore | judge | v1.17.1 |
|---|---|---|---|---|
| OpenRouter, Claude Opus 5.6 (176; $0.66) | main | Muse Ember 1.1 (160; $0.01) | GPT-6.1 Terra (168; $0.17) | worker GPT-6.1 Terra, judge Claude Sonnet 5.6 (170; $0.33) |
| OpenRouter, GLM-5.4 (157; $0.37) | Claude Opus 5.6 | Muse Ember 1.1 | GPT-6.1 Terra | worker GPT-6.1 Terra, judge Claude Sonnet 5.6 |
| OpenRouter, Kimi K3.2 Flash (no score; $0.04) | Claude Opus 5.6, 18x | Muse Ember 1.1 | main | plan GPT-5.5 Pro (163; $32), 882x |
| Anthropic, Claude Opus 5.6 | main | Claude Haiku 5.5 (160; $0.02) | main: one family | worker Claude Sonnet 5.6 |
| Anthropic, Claude Sonnet 5.6 | Claude Opus 5.6 | Claude Haiku 5.5 | main | worker main |
| OpenAI, GPT-6.3 Astra (175; $1.32) | main | GPT-6 Luna (157; $0.02) | main | worker GPT-6.1 Terra |
| OpenAI, GPT-6 Luna | GPT-6.1 Terra, 8x | main: nothing better is as cheap | main | plan GPT-6.3 Astra, 62x |
| z.ai, GLM-5.4 | main | GLM-5.3 (157; $0.10) | main | worker main |
| a list without prices lol can read (Requesty, most local servers) | main | main | main |

### Dynamic: say it in words, per command
How words map to roles:
| You say | Main (orchestrator) | Workers / subagents | Judge, explore |
|---|---|---|---|
| "using X" / "with X" | **stays your default** | X | unchanged |
| "just X" / "only X" | X | X | X |
| "X orchestrates" / "main X" | X | unchanged | unchanged |
| "X plans" / "X for explore" / "X judges" | unchanged | unchanged | that role = X |
The orchestrator is the one model you chose with `/model`; a plain "using X" never silently swaps it.

**A list for any role.** Every role but main takes several models, one rule for all (plan, explore, worker, judge/review, compact, advisor through plan, custom roles through worker):
- **Commas or "and" mix**: "workers deepseek 4, hy4 flash, sonnet". Agents of the role started in parallel rotate across the mix; each call falls back through the rest of it.
- **` then ` falls back** ([decision 016](../decisions/016-provider-failover-words.md)): "workers deepseek 4 then hy4 flash then sonnet". Every agent starts on the first; the others stand in for that call only, in order, when a call fails on 016's conditions (before any output: a 429, a 5xx, no connection, 401/403/404, a key that cannot be read, no credit), after the ref's own chain.
- **Both**: "workers ds 4, hy4 flash then sonnet" is a mix of two with sonnet behind both. Split on ` then ` first: the head is the mix, the tail the fallbacks.
- **The judge** starts on the first model of its list of a family that did none of the work; none → the list's order.
- **Main is one model**, the boss with its prompt cache: a mix for it ("main kimi, glm", "just kimi, glm") is refused with the `then` form as the fix; "kimi then glm orchestrates" sets its fallbacks as `/model kimi then glm` does.
- A name the catalog lacks in a list is said, and main takes its seat; a list of which nothing resolves is refused.
- **A version nobody said is a guess.** A model knows the versions of its training: asked for "subagents with glm/zai", one wrote `zai/glm-4.6`. So when a name in `set_models` or `task {model}` has a version that the user's words don't hold, but they do name its family or vendor, lol looks the family up as the user said it, which is what `/model glm` takes, and the answer says so: `glm-4.6 is no version the user named: glm → openrouter/z-ai/glm-5.4 (name it again to keep it)`.
  - **Once.** Named again after main read that, by `set_models` or `task {model}`, it stands: main may know better ("the cheapest glm"). Two calls of one reply are one time.
  - The user's words are all of this conversation: every message (without the files it attaches), the lines typed while a run works, the answers to `ask`, and after a resume what the stored conversation holds of them. The last mention counts: "glm 5.1" said, "glm-5.3" written → glm 5.1. A version may stand apart from its name ("deepseek flash 1017", "opus version 5", "the old sonnet, 5"); a number that counts agents is none.
  - A version the user did say stays exactly that, and so does a model lol itself told main of (the staff, the short list, an answer of `set_models`), and a version the project's instructions name beside its family. A family nobody named stays as main wrote it.
  - The kind main chose stays when it exists in that generation: "claude" said, `claude-haiku-4.5` written → the newest haiku; "glm" said, `glm-4.5-air` written → the newest glm, since the newest air is a generation older.
- Auto staff still picks one model per role; your list for a role replaces it. `/model` shows a list as its first model and how many more: `worker ds-4 +2`.

**When a change takes hold.** Subagents started after it use it at once. The main agent, the command's judge and the compactor cannot switch while a command runs: a change until exit or "from now on" moves them from your next message, one for this command never does, and `set_models` answers with what did not switch and names `/model`.

Model choices in plain words apply to **that command only**, unless the words say "from now on" / "always" (then the main model persists like `/model`; the other roles last until lol exits). lol resolves names against the catalog of the profile in use ([15 § 5](15-contracts.md) `set_models`).

Worked example (one router, several upstreams behind it, auto staff on, the default):
```
$ lol
/model glm 5.4                    → work/mar/glm-5.4 (persisted); the other roles: auto staff from mar's catalog
/planx with just glm: rate limits for the public API
                                  → this /planx only: every role = glm-5.4
/feature docs/plans/…/101-rate-limits/
                                  → back to the auto staff
/feature do this plan docs/plans/…/101-rate-limits/ using kimi k3
                                  → this run: workers = kimi-k3; main stays, plan and judge = auto staff
from now on just glm 5.4          → persisted: every role = glm-5.4, auto staff off
```
The status line always shows the live staff (`opus + glm`), `/model` prints it after every pick, and each subagent row in the agent panel shows its model as `provider/model[window]` (`zai/glm-5.4[200k]`), so nothing is hidden.

## Limits
`/feature` merges when CI is green and every review thread is answered and resolved; no review or approval is waited for. A person's comment outside a thread that nobody answered holds the merge back once (and once more after an edit), so that the agent reads it, and no more ([15 § 3b](15-contracts.md)). A red or pending check, an open thread or requested changes are a signal to fix, never to bypass. When only a rule no agent can meet still blocks (a required approval), lol merges with `--admin` if the user has admin permission on the repo, pinned to the head it checked, and the report names the rule; without that permission it reports blocked ([decision 007](../decisions/007-admin-merge-opt-in.md)).
