# lol v1.1: rock solid, and great at shipping products

## Goal
Fix what a deep dive of v1.0.0 found, in every area, and make lol work like a good lead: strong models aimed at products, tools that see the result, workers that report as they finish, a user who can steer at any moment. Quick and cheap, from the inner loop to CI.

## How to read it
- **[findings/](findings/) = the problems:** one row each: where, what breaks, a hint, the test that bites. Written by the agent that found them.
- **01-04 = the strategy:** one file = one big PR = one hive, its seats ready to dispatch.
- **`/feature docs/plans/2026/12/20/101-v1-1-rock-solid/` = the execution**, in a new session that knows only these files: it starts every PR whose `depends_on` in `status.yml` is merged, dispatches the seats, lands it, starts what that unblocked.

## Scope
- **In:** the findings. **Out:** macOS, paid eval runs, account pools in lol (the router has them), permissions, new commands or flags.
- **Assumed:** most runs go through multi-ai-router (owner, 2026-12-20), so that path is proven first, beside direct keys.

## Context
- v1.0.0, `a29bb59`, main green. Three sweeps on 2026-12-19/20 by Fable and Opus agents: **hunt** (per area), **disprove** (findings and fixes attacked through a current debug build), **gaps** (between areas). A row says what survived; IDs keep the hunter's prefix.
- P0 loses data, stops or blinds a normal run · P1 wrong in real use · P2 edge or slow · P3 polish.
- Held up, leave alone: SQLite under many processes, call/result pairing, cancellation, ownership, the signature chain of `lol update`, ignore rules, TLS, SIMD, `batch`.

## The four PRs
| PR | What | Seats | Starts |
|---|---|---|---|
| [01-hotfix](01-hotfix.md) | v1.0.1: password prompts kept off the model, current Claude models, web, non-UTF-8, regex edits, first clone | 4 | now |
| [02-core](02-core.md) | all of `src/`: loop, providers, hive, tools, guards, store, UI, the tests that bite | 10 | after 01. Critical path |
| [03-devex-ci](03-devex-ci.md) | compiler, scripts, CI | 4 | after 01, beside 02, in a worktree |
| [04-prompts-docs-release](04-prompts-docs-release.md) | prompts, skills, docs, v1.1.0 | 3 | after 02 and 03 |

Big on purpose: one integration, one gate, one review each. Split only if 02 is not green two days after its last seat: along hive + loop + provider against the rest.

## How to ship it
- **Never idle.** Dispatch every ready seat in one response. While seats build, the coordinator does what waits on nobody: spec lines, the PR body, the next PR's briefs, a first build of the next worktree.
- **03 starts the moment 01 merges,** beside 02. While 02 sits in CI, 04's drafts are written against its branch.
- **Integrate as reports land,** one commit per seat, `bin/check <paths>` each time. The full gate runs once per PR, when the last seat is in, not per seat.
- **Open the PR early,** at the first green wave, so CI grades while the rest is built. Push in batches: each push is a CI run.
- **Force on the critical path:** strongest models and first free slot go to loop, provider, hive. Everything else fits around them.
- **Find the next problem before it finds you:** a red test elsewhere, a wrong row, a spec line that lies goes to its owner at once; a new P0 or P1 joins the findings, the rest goes to the PR's "Next".
- **Decide, write it in the PR body, go on.** Blocked seat: mail, another row meanwhile. Two failed tries at one row: the strongest model gets it; then it is deferred by name.
- **Land fast:** `bin/pr-wait`, fix red at the cause, `bin/pr-merge`, next file.

## Decisions
- **Hotfix first, as v1.0.1:** a default run on an Anthropic key fails on every current Claude model; nobody should wait for the rest.
- **SQLite stays:** 15 real processes, kill -9, nothing lost. Only long locks and retention change.
- **User lines are part of the goal,** not chat: pinned, shown to the judge, above the goal where they differ.
- **Background by default when several tasks go out:** main must stay reachable.
- **`look` is a param of `web`**, with the machine's browser (decision 018): text outline first, then the picture. No bundled browser.
- **`until` on `bash`** instead of a wait tool: one param, and the promise in the prompt becomes true.
- **Aliases over lessons:** call shapes models are trained on are accepted; a refusal costs a round trip.
- **Retention by age, then count:** a week of sessions, then the latest 4.
- **The opening of `system.md` may be rewritten** (owner, 2026-12-20: "if needed, to be much better"): bold, elite, **high expectations said outright**, proud of what it ships, aimed at the people who use it. The tests that pin the old words change with it. It must read better to a fresh agent, old against new; else the old one stays.
- **Reasoning on Anthropic: adaptive + effort**, old form only when the model asks for it.
- **A check after each edit in the background is not in v1.1:** which command is "the check" has no good answer yet; measured later.
- **Findings apart from plan, few big PRs** (`.claude/commands/planx.md`): the finder writes the fact once; the plan says how to go about it, and leaves the solution to the seat that reads the code.

## Preflight
- `gh` logged in, main green. vcpkg bootstrapped by hand on the planning machine, as `bin/setup` refused without `clang-format-19` and `clang-tidy-19` (CO5). Install both before `bin/check`: `apt-get install clang-format-19 clang-tidy-19`.
- No new dependency. Chrome or Chromium only for `look` by hand.

## Done when
- Every P0 and P1 row is closed by a test that was seen red; what is left open is named.
- `lol -p hello` works with the strict fakes of all three dialects, and once by hand through the router and with an Anthropic key.
- e2e: one ask, three lines typed mid-run, two compactions, four background workers, one of them on a provider that goes down → `met`, all three lines honoured, nothing left behind.
- `bin/soak --steps 2000` flat; 10 processes × random kill -9: 0 lost.
- The CI and inner-loop numbers of 03 are met, or stand in § Limits.
- `v1.0.1`, then `v1.1.0` are published.

## Final gate
`heavy bin/check` on main, every `bin/ci <leg>` green.

## Risks
- **02 is wide.** Ten seats, one tree: `session.cpp`, `loop.cpp` and `toolbox.cpp` are asked for by others, so their owners land those hooks in wave 1.
- **Pinned tests change on purpose:** `provider_anthropic_test.cpp:94,138`, `mcp_http_test.cpp:466,497,514`, `mcp_manager_test.cpp:523`, `forge_tools_test.cpp:499`. Each PR says why.
- **Prompts can get worse unmeasured:** no paid runs. Dry judge cases, renders and the reference lint guard the facts, not the taste.
- **Provider behaviour read from docs, not seen live:** the Claude 400s, invalid UTF-8, index reuse. The first run with a real key is part of 01.
