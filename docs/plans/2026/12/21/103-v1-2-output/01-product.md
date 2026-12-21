# 01 — PR 2: the product

> Part of [overview.md](overview.md). Branch `feat/v1-2-output`. 14 seats, one checkout.

**Aim:** close what § Limits admits where it costs a user time, money or a finished run, then the best new thing each area can add without a new concept.

## Strategy
- **Listed rows first, then hunt.** Each seat closes its rows, then reads its own area for what a real run would trip on, and fixes the worst few it can prove.
- **Prove it red.** A row without a test that failed before the change is not closed.
- **A row can be wrong.** The seat reads the code first and strikes a wrong row with the `file:line`.
- **Shared spec files** (`docs/idea/00-thesis.md`, `15-contracts.md`): one-line edits about your own change, in place; never a rewrite.

## Seats
Files of branch `ci/fast-ci-dev` are off limits here: `src/lol/tools/{walk,fs,tasks}.*`, `src/lol/tools/process.cpp`, `src/lol/store/db.*`, `src/lol/app/model_hub.*`, `src/lol/ui/repl.cpp`, `scripts/**`, `bin/**`, `cmake/**`, `CMakeLists.txt`, `.github/workflows/ci.yml`. One exception is named below.

| Seat | Owns (with their tests) | Rows |
|---|---|---|
| ui | `src/lol/ui/**`, `docs/idea/10-ui.md` | CO6a: code blocks highlighted, diffs red and green, no dependency; UI7 stale rules after narrowing; UI3 as far as it goes without `repl.cpp` |
| desk | `src/lol/app/` repl, repl_desk, screen_observer, picks_screen, observers, run_board, pulser, title, json_events, tool_facts, run_facts, input, headless, bug_report; `src/lol/cli.*`; `docs/idea/01-cli.md` | the run's report stays the last word (a late turn replaced it); a check or PR hidden by a shell line; the ETA; a stop with exit 4 that a person notices |
| session | the rest of `src/lol/app/`, `src/lol/store/` but `db.*`; `docs/idea/07-storage.md` | files untracked before the run are not the run's mess; hot reload's stale env names; a slow git or model list holding the start; `/clear` and `/resume` |
| loop | `src/lol/agent/` loop, run, judge, compact, history, context, toolset, batch, ask, user_work, commands, pr_ledger; `docs/idea/03-agent-loop.md` | AL8, AL9, DZ4, QA6 (with provider) |
| hive | `src/lol/agent/` subagents, staff, staffing, mailbox, ownership, files, frontmatter, glob; `src/lol/app/` worktree, plan_status, plan_handover; `docs/idea/05`, `06` | trash that never empties; a stacked child not restacked; a loosely written `model:`; a key in `-w <name>` |
| provider | `src/lol/provider/**`, `docs/idea/02-providers-and-profiles.md` | QA6: messages shared, not copied; RT9: quirks and cache marks by the account that serves the model; cost of a reply cut or stopped |
| net-perf | `src/lol/net/**`, `src/lol/simd/**`, `bench/**`, `src/main.cpp`, `docs/idea/16-systems-tricks.md` | first token 31.9 ms against 10; binary size by symbol; NP18 compressed model lists; the slowest files to compile |
| files | `src/lol/tools/` edit, edit_match, write, read, grep, glob, index, near, output, bash, executor, tool; `FileBatch` in `tools/fs.cpp` | FT15 (decision 013 first), FT17; signed URLs in output |
| forge | `src/lol/tools/forge/**`, `src/lol/guards/**`, `docs/idea/09-hygiene.md` | `pr_write reply` fetching only the named threads; `guards.cpp` (2,750 lines) split by concern, behaviour unchanged |
| web-mcp | `src/lol/tools/web/**`, `src/lol/tools/mcp/**`, `src/lol/agent/imports.*`, `src/lol/config/**` | a rate-limited DuckDuckGo with no way on; MCP servers other agents configured; PR11 |
| prompts | `prompts/**`, `skills/**`, `evals/**`, `docs/idea/04`, `08` | judge cases for lines typed mid-run; the report's shape; prompt bytes that earn nothing |
| release | `install.sh`, `ci/**`, `src/lol/update/**`, `.github/workflows/{release,pages,cache-prune}.yml`, `docs/idea/11` | a 0775 `~/.local/bin` refused; release notes that drop unconventional subjects |
| docs-site | `site/**`, `README.md`, `docs/guide/**`, `docs/README.md` | the landing page and guide a newcomer reads first |
| dogfood | `findings/dogfood.md` | lol on real asks, through a router; defects mailed to their owner |

## Ideas (after a seat's rows; kept only if it measures better, else named in the report and dropped)
No new command, flag, config key or tool. Source of the first: two recorded v1.x runs of small fixes, where 6 of 15 and 5 of 11 tool turns held nothing but `todo`, `done_when` or `skill`: a third to a half of the round trips.

| Idea | What the user gets | Seat | Measure |
|---|---|---|---|
| No turn for bookkeeping | the same work in fewer round trips, on any model: a reply that only ticks a list is told once, in its result, to send that along with real work | loop, with prompts and dogfood | bookkeeping-only turns per run, before and after |
| Receipts | a PR body that ends with what lol itself recorded: each check, its exit code, whether anything changed after it; not what the model says it ran | forge, with desk (the recorded facts) | the table equals the record in an e2e; nothing when there is no record |
| It has been here before | time and cost from the first second, from this repo's own finished runs in `lol.db`, instead of `?` until an item is done | desk, with session (the store) | error of the first estimate on recorded runs; `?` when there are too few |
| Back at the desk | the first key after a long absence shows what happened meanwhile in at most three lines, once | desk | a golden; silent when nothing happened |
| The product shows itself | the landing page plays a real recorded run, text in the page, no video, no third party | docs-site | page weight; readable without motion |

## Gate
Per seat: its tests, then `bin/check <its paths>` (79). Then, on the combined tree: `heavy bin/check`, two fresh reviewers, the PR.
