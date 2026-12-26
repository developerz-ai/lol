# 106 — v1.11: lean and solid

**Goal (owner, 2026-12-25):** the best project of its kind in every area: fast, efficient, great to build with, great CI. v1.4 to v1.10 added reach (macOS, the action, the web page, routers that mix); this one pays for it: the binary gets its room back, the known gaps that cost a user a round or a wrong line are closed, and the way to a merged PR gets shorter.

**Context.** v1.10.0 is out. A row comes from [`docs/idea/00-thesis.md` § Limits](../../../../../idea/00-thesis.md#limits), the `next_step` and the open G rows of [plan 105](../../23/105-v1-4-everywhere/overview.md), or a number that is close to its budget: the binary is 16.95 MiB for a budget of 17, so the next feature would stop a release. A row is closed by a test that was seen red or by a number before and after, or stays in § Limits with what was learned.

## Rows
| Seat | What it closes | Files |
|---|---|---|
| perf | the binary at 16.0 MiB or less; fewer instructions before the first token; idle memory back from 13.1 MiB | `CMakeLists.txt`, `CMakePresets.json`, `cmake/`, `vcpkg*`, `ci/build-musl.sh`, `bench/`, `src/main.cpp`, `src/lol/simd/`, `src/lol/app/startup.*` |
| history | `↑` reaches the lines of earlier sessions; an older line edited no longer replaces the draft; the store | `src/lol/store/`, `src/lol/app/{stored_history,session_record,repl_desk,repl}.*`, `src/lol/ui/repl.*` |
| ui | the screen at its best: panel, markdown, status line, resize | `src/lol/ui/` but `repl.*`, `src/lol/app/{screen_observer,picks_screen,title,eta,run_board,checklist}.*` |
| judge | a wrong figure or word in a report costs a corrected line, not a round (G31); changed tests cost none when the ask or the report says why (G34) | `prompts/judge.md`, `src/lol/agent/{judge,claims,bent,change_shown}.*`, the judge suite |
| report | the report the user reads is the accepted one, true and whole (G28, G29, G33, G39, G40, G45) | `prompts/system.md`, `src/lol/agent/{run,report}.*`, `src/lol/app/{run_facts,tool_facts,ended_call,gate_baseline,unpushed,so_far}.*` |
| loop | git is not asked on every quiet step; fewer tokens for a finished task | `src/lol/agent/{loop,compact,context,history,repeat,batch,imports,toolset}.*` |
| hive | a cheap main does not take the planner's model by accident; workers and worktrees after a `kill -9` | `src/lol/agent/{subagents,mailbox,ownership,staff,staffing,failover,pr_ledger}.*`, `src/lol/app/{worktree*,auto_staff,session_staff,staffed_model}.*` |
| provider | a refusal of the content (403) is told as what it is; OpenRouter's hosts | `src/lol/provider/`, `src/lol/app/{provider_fix,outages,model_hub,list_refresher,connect}.*` |
| net | the network, the OS layer and process start, hunted for bugs and needless work | `src/lol/{net,os,proc}/` |
| guards | nested `.gitattributes`, a merge commit's message, the owner of a data copy, the user's database read off the run's thread | `src/lol/guards/`, `src/lol/tools/{git_stop,index_git}.*`, `src/lol/app/{user_data,data_copies,uncommitted_proof}.*` |
| files | `glob` keeps five ignored paths, not all; search and edit on large trees | `src/lol/tools/{walk,glob,grep,read,edit,edit_match,write,fs,near,regex_guard}.*` |
| exec | a list of two in `web {look}` (G37), what a try left in a cache (G47), bash, MCP and the forge | `src/lol/tools/{bash,process,executor,output,watch,tasks,listening}.*`, `src/lol/tools/{web,mcp,forge}/` |
| ci | a PR's verdict sooner; fewer runner minutes; the nightly | `.github/workflows/`, `scripts/ci*`, `scripts/lib/{ci-*,shards,scope,workflow,tidy*}.ts` |
| dx | the inner loop and the scripts a contributor meets first | `bin/`, the other `scripts/` |
| e2e | issue #166: the macOS end-to-end test that failed the nightly, and every test with the same fault; the slowest tests | `tests/e2e/`, `tests/support/` |
| front | README, community files, the guide true for v1.10 | `README.md`, `CONTRIBUTING.md`, `SECURITY.md`, `.github/ISSUE_TEMPLATE/`, `docs/guide/` |
| site | the landing page and the docs site: speed, search engines, accessibility | `site/`, `docs/assets/` |
| deck | the page of lol on the web | `web/apps/web/`, `web/packages/i18n/` |
| relay | the relay, the protocol and the database of lol on the web | `web/packages/{relay,protocol,db}/`, `web/docker/` |
| ship | the action asks once per commenter; install, update, release | `action.yml`, `ci/` but `build-musl.sh`, `install.sh`, `src/lol/update/` |

Every seat also cleans its own files (owner, 2026-12-25: "great dev exp, cleanup, RAII, hygiene"): each process, descriptor, temporary file, transaction and terminal mode is owned by an object that releases it; no swallowed error, dead code, stale comment or test that leaves something behind.

Then, on the combined tree: independent reviews (spec, memory and races, security), and v1.10 against this branch on real asks.

## Decisions
- **One big PR**, seats on disjoint files, one shared build. A draft goes up as soon as the tree compiles: CI has the compilers and sanitizers this machine lacks.
- **No new command, flag, config key or dependency.** What is here gets better.
- **Paid runs:** the judge suite at most $3, real asks at most $5, both on cheap models. Nothing else is paid.

## Done when
- Every row is closed or its limit restated with a number.
- The musl binary is 16.0 MiB or less, and every budget in `bench/budgets.json` is met on the release runner.
- `bin/check` green by CI's legs, every review thread answered, the PR merged with `bin/pr-merge`, the nightly green and #166 closed.
- v1.11.0 released, `lol update` from 1.10.0 lands on it, the site and lol on the web run what was merged, `main` is clean.
