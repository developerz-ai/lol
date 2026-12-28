# 107 — v1.14: long runs that land right

**Goal (owner, 2026-12-28):** a great tool for long jobs: one ask, hours to days, many PRs. Fast, lean, good to build with, everything merged and released.

**Context.** v1.13.0 is out. lol already waits out outages and limits, survives a `kill -9`, sums up long histories and judges the end. Two studies (the archived `claude-task-master`; what other CLIs and papers report as of 2026-12) were held against the code. What they left is below: what is lost at a summary, what is trusted for too long, and what a merge starts that nobody looks at.

## Rows
| Row | Seat | What is wrong today | What closes it |
|---|---|---|---|
| L1 | forge | `gate()` (`src/lol/tools/forge/merge.cpp`) reads GitHub alone: answer "fixed", resolve, merge, and the old green head lands without the fix | commits of the PR's branch that are only here refuse the merge, with their shas |
| L2 | forge | red, fix, red never ends: a `pr` wait holds the turn, so the judge and its ladder never see it | failing heads are counted per PR; from the third the `failing` text says to change the way: reproduce it here, then the strongest model. No hard stop |
| L3 | forge | a review bot out of quota fails its check, and `decide()` calls that red CI | such a check is named, not counted |
| L4 | forge | a merged PR is `green, already merged`; a deploy or a job of the default branch that turns red after it is not seen while the next PR stacks on it | the merge starts a wait for the checks of the merge commit; red wakes main once, green and none are silent |
| L5 | memory | `messages_archive` holds what a summary replaced, word for word, and nothing reads it | the summary names a file with that text, to `grep` before work is done again; also after a resume |
| L6 | proofs | `run_rules()` pins `goal.md` alone, so after the first summary a `/feature` run has lost "keep the plan's prose true" and "clean the diff", while the pins say that the plan is right | both rules stand in `goal.md` |
| L7 | proofs | PR 9 can break what PR 1 proved: a proof from before the last merge still counts at the end | `met` with two or more merged PRs and a command proof older than the last merge → one more round, once a run: run these again on the default branch |
| L8 | hive | worker 7 repeats the dead end of worker 2, unless main thinks of saying so | a new worker's first message has the plan's `works` and `tried_failed`, at most 2 KB |
| L9 | cache | an instruction file, a skill or a role that changed gives the next run a new system prompt: the conversation is written to the vendor's cache anew, 1.25 × 100k tokens at 100k | main is told the change and keeps the prompt until the next summary, as for the environment block |
| L10 | resume | the picker says how a session ended, not how far it got (04 § `/resume`, "Planned") | progress, PRs and the plan's name per row |
| L11 | headless | nobody can see or steer `lol -p`: `LOL_LINK` is for the REPL alone | the same link with `-p`: events, state, a line added to the goal |
| L12 | encoder | the whole history becomes a JSON tree at each step, only to be written out and thrown away: 64 ms at 3 MB, 83 % of a step's instructions (00 § Limits) | the body is written straight into its buffer, the same bytes as before |
| L13 | dx | #208: `bin/setup` on a fresh Ubuntu leaves `bin/check` refusing; the state of the project takes six commands to see; a flaky test is found by reading old runs one by one | setup installs clang-tidy 22 there; `bin/state` says it all in one call |
| L14 | proof | #212, #213: two tests depend on the file system's clock tick. A crash or a reboot needs a person who types `lol -c` | the tests wait for the tick; a recipe that goes on by itself, tested with a `kill -9` |

## Seats
A seat's files are its lock. `docs/idea/` is the coordinator's: a seat hands over the text and where it goes.

| Seat | Files |
|---|---|
| forge | `src/lol/tools/forge/**`, `src/lol/tools/services.hpp`, `src/lol/app/{unpushed,tool_services,toolbox}.*`, `skills/pr-land/`, `tests/forge_*`, `tests/app_unpushed*` |
| memory | `src/lol/agent/compact.*`, `src/lol/app/session_record.*`, new `src/lol/app/transcript.*`, `prompts/compact.md`, their tests |
| proofs | `src/lol/agent/{run,judge,pr_ledger,commands}.*`, `prompts/commands/{goal,feature}.md`, their tests |
| hive | `src/lol/agent/{subagents,mailbox,ownership}.*`, `src/lol/app/plan_status.*`, their tests |
| cache | `src/lol/app/{sent,session,session_staff,session_run}.*`, `src/lol/agent/{context,imports}.*`, their tests |
| resume | `src/lol/ui/picker.*`, `src/lol/app/repl_desk.*`, `src/lol/store/**`, `src/lol/cli.*`, their tests |
| headless | `src/lol/app/{headless,link,link_events,json_events}.*`, `docs/decisions/030-link.md`, their tests |
| encoder | `src/lol/provider/**`, `tests/provider_*`, `tests/fixtures/` |
| dx | `bin/`, `scripts/`, `ci/`, `.github/`, `.claude/`, `CONTRIBUTING.md` |
| proof | `tests/tools_state_test.cpp`, `tests/update_self_update_test.cpp`, `tests/e2e/guide_scripts_test.cpp`, `docs/guide/`, `README.md`, `site/` |

## Decisions
- **One big PR**, one checkout, one build: the coordinator builds, runs the tests and hands each red line to its seat. A seat checks the syntax of its own files and no more, because ten builds at once were what made the last big rounds slow (plan 106, `tried_failed`).
- **No new command, flag, config key or dependency.** `LOL_LINK` loses an exception.
- **Not taken:** reviewers as a gate for each PR and a second judge with tools (both cost a model run per PR and need a paid comparison first); a memory that lol writes by itself (measured elsewhere: no gain, 20 % more cost); hooks and webhooks (decision 002).
- **No paid runs.**

## Done when
- Every row has a test that was red before, or a number before and after, and its doc.
- `bin/check` green by CI's legs, every review thread answered, the PR merged with `bin/pr-merge`; issues #198, #199, #208, #211, #212 and #213 closed by what is on `main`.
- v1.14.0 released, `lol update` from 1.13.0 lands on it, the site and lol on the web run what was merged, `main` is clean.
