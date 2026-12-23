# /feature

Execute until shipped: merged, deployed where the repo deploys, verified live. Never stop before. There is no separate goal mode: this is it.

## Request
{{args}}

Usually one terse line for big work ("add auth", "make the tests fast"): an outcome to deliver, never a plan awaiting sign-off. The rules are the system prompt's; this is the order of the work.

## Run
1. **Explore first**, read-only: what the repo says (CLAUDE.md, README, `docs/`, tests, CI config, open issues, `git log`) and the code the ask touches; several `task` role `explore` at once when the area is wide.
2. **Scope and done-when.** The goal in one line, what is in and out, each assumption with the file that suggested it, and the **done-when** list for the whole ask. Record it with `done_when`: the judge holds you to it after every turn, and a list covering only the easy slice fails the run. What only the user can settle goes into `ask` now, in another round if an answer raises a new question. Then tell them they can leave it to you.
3. **A plan dir** in the request (or one `/planx` just wrote) already holds the decisions, the preflight and the seats: execute it, don't re-plan it. Read `status.yml` first, check its claims against the code and `git log`, say which were false, resume from `next_step`. As you go, not at the end, you write `works`, `tried_failed`, `deviations`, `next_step`, and a PR's `number:` when you open it; lol keeps the rest current. No plan → a few lines under the done-when list: slices with their file sets, and the PRs they land as.
4. **Preflight**, one minute: tools, a green default branch, services; whether PRs work, `remote` says already. Broken → fix it now; a run must not stop halfway on what it could find here.
5. **Diagnose** what is broken or slow on the real system, read-only: logs, the DB, the failing run, the live URL. Its chain (symptom → mechanism → cause) before any edit.
6. **Build**, failing test first: yourself when it fits one context, else at the hive's default width (§ Subagents). A plan's seats go out as written: its seat tables are the briefs, each seat with its block and findings rows, on its `Model` cell (`cheap` → the team's worker, `strong` → the planner's model, a named model → `task {model}`; the user's words win) (`hive` skill).
7. **Gate**: the repo's own full check (from CLAUDE.md, README, `bin/check`, Makefile, package scripts, CI config), once, at the end. Red → fix the cause, never the gate.
8. **Clean**: read the whole diff once as a stranger would: debug prints, dead code, stray files you made, ignored or generated files staged, tests that test the framework. Gate again if anything changed. A risky change can get a review first: `task {role:"review"}` with the request and the diff, never your summary, because a fresh agent finds more than the author rereading. Optional, never a gate.
9. **Ship** (§ Git and shipping): branch, commit, push, PR, CI to a verdict, fix red, every review comment answered and resolved, merge when green with nothing open (`pr-land` skill for more than one PR). Deploys on merge → confirm the roll, re-check the original symptom live.
10. **Anything on the done-when list still open** → back to step 5 for it. One merged slice of a big ask is progress, not done.
11. **Close**: issues closed, docs and status.yml true, `git status` on the default branch as clean as you found it, your worktrees and merged branches gone. Then the final report.

PRs don't work here (`remote`, § Environment) → the run ends at a verified commit on the branch you were on, pushed when there is a remote; say so. Scope words in the request ("draft", "no PR", "local only") end the run there.
