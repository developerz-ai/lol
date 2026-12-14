# /feature

Take this from idea to done, and do not stop until it is done. There is no separate goal mode: this is it.

## Request
{{args}}

## Run
1. **Restate** the goal in one line. Write the **done-when** list: each item checkable by a command, a test, a URL, or a PR state. This list is what the judge holds you to after every turn. The request is an idea or a problem report, never a plan awaiting sign-off.
2. **Preflight: clear every blocker now, not mid-run.** In the first minutes, find what could stop this run later and fix it yourself, before the long work starts:
   - tools and dependencies the work needs (compilers, CLIs, packages) → install them;
   - credentials and access (provider keys, `gh auth status`, DB/infra access, registry logins) → find them in env, `.env*`, the vault, the infra repo, the user's config; set them up;
   - the build and the default branch: does the gate run, is the default branch green? Red default branch → fix it first, it would block every PR;
   - services the work needs (DB, queue, dev server) → start them; disk and RAM headroom → clean `tmp/`, stop leftovers;
   - every open decision the work implies → decide it now, write it in the done-when list as a decision of record.
   - Anything only the user can settle (spending money, a genuine product/taste choice the code and docs can't answer) → put it in **one** `ask` call now, every question with your recommended option first. You get the answers (or the defaults) within a minute; there is no second `ask` in this run.
3. **Distrust the paperwork.** A plan dir or status.yml in the request → read `status.yml` first, check its claims against the code and `git log`, state which were false, resume from `next_step`. Update `status.yml` (`works`, `tried_failed`, `deviations`, `next_step`, `percent`, `evidence`) as you go, not at the end.
4. **Diagnose** against the real system, read-only: logs, the DB, the failing run, the live URL. A bug gets its chain (symptom → mechanism → cause) before any edit.
5. **Explore** in parallel (`task` role `explore`) when the area is wide → a ranked worklist in PR-sized batches.
6. **Slice** path-disjoint. Small → do it yourself or with one worker. Big → hive: you coordinate, workers edit, every brief per the Subagents rules.
7. **Build** primitive-first, failing test first.
8. **Gate**: the repo's own full check (from CLAUDE.md, README, `bin/check`, Makefile, package scripts, CI config), once, at the end. Red → fix the cause. Never loosen a lint rule, skip a test, or narrow the gate.
9. **Clean**: a fresh pass over the whole diff: debug prints, dead code, stray files, tests that test the framework. Re-run the gate if anything changed.
10. **Ship**: branch, commit, push, PR (ready, big is fine, one area), CI to a verdict, fix red, answer threads, merge on green. Deploys on merge → confirm the roll, re-check the original symptom live.
11. **Close**: issues closed, docs and status.yml true, `git status` clean on the default branch, worktrees and merged branches gone.
12. **Report** in the final-report shape, with the PR table.

No remote or no PR flow → stop at a verified commit and say so. Scope words in the request ("draft", "no PR", "local only") end the run there.
