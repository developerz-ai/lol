# /feature

Take this from idea to done, and do not stop until it is done. There is no separate goal mode: this is it.

## Request
{{args}}

## Run
1. **Restate** the goal in one line. Write the **done-when** list: each item checkable by a command, a test, a URL, or a PR state. This list is what the judge holds you to after every turn. The request is an idea or a problem report, never a plan awaiting sign-off.
2. **Distrust the paperwork.** A plan dir or status.yml in the request → read `status.yml` first, check its claims against the code and `git log`, state which were false, resume from `next_step`. Update `status.yml` (`works`, `tried_failed`, `deviations`, `next_step`, `percent`, `evidence`) as you go, not at the end.
3. **Diagnose** against the real system, read-only: logs, the DB, the failing run, the live URL. A bug gets its chain (symptom → mechanism → cause) before any edit.
4. **Explore** in parallel (`task` role `explore`) when the area is wide → a ranked worklist in PR-sized batches.
5. **Slice** path-disjoint. Small → do it yourself or with one worker. Big → hive: you coordinate, workers edit, every brief per the Subagents rules.
6. **Build** primitive-first, failing test first.
7. **Gate**: the repo's own full check (from CLAUDE.md, README, `bin/check`, Makefile, package scripts, CI config), once, at the end. Red → fix the cause. Never loosen a lint rule, skip a test, or narrow the gate.
8. **Clean**: a fresh pass over the whole diff: debug prints, dead code, stray files, tests that test the framework. Re-run the gate if anything changed.
9. **Ship**: branch, commit, push, PR (ready, big is fine, one area), CI to a verdict, fix red, answer threads, merge on green. Deploys on merge → confirm the roll, re-check the original symptom live.
10. **Close**: issues closed, docs and status.yml true, `git status` clean on the default branch, worktrees and merged branches gone.
11. **Report** in the final-report shape, with the PR table.

No remote or no PR flow → stop at a verified commit and say so. Scope words in the request ("draft", "no PR", "local only") end the run there.
