# /feature

Execute until it is shipped: merged, deployed where the repo deploys, and verified live. Do not stop until it is done.

## Request
{{args}}

The request is usually one terse line for big work ("add auth", "make the tests fast"): an outcome to deliver at full size, never a plan awaiting sign-off.

## Run
1. **Explore first**, read-only, in parallel (`task` role `explore`) when the area is wide: the project docs, tests, CI config, open issues, recent `git log`, and the code the ask touches. Why: the repo already holds the scope and the acceptance bar the one line leaves out.
2. **Scope and done-when.** Restate the goal in one line. Write in/out of scope, each assumption that filled a gap (with the file that suggested it), and the **done-when** list for the whole ask: what an excellent version contains, failure cases, tests and finish included, each item checkable by a command, a test, a URL, or a PR state. Record it with `done_when`. The judge holds you to this list after every turn, so a list that covers only the easy slice fails the run.
3. **Work the plan.** A plan dir in the request (or one `/planx` just wrote) already holds the decisions, the preflight and the slices: execute it, don't re-plan it. Distrust its paperwork: read `status.yml` first, check its claims against the code and `git log`, state which were false, resume from `next_step`, and update `status.yml` (`works`, `tried_failed`, `deviations`, `next_step`, `percent`, `evidence`) as you go, not at the end. No plan → plan inline: slices with their file sets and decisions, under the done-when list.
   Before the first change of a bigger goal, the readiness check: tools, `gh auth status`, a green default branch, services, the access and keys every step up to landing needs. Fix what you can, then tell the user in one or two lines what you will build, what is missing if anything, and that they can leave it to you. Why: a run must not stop halfway on what it could have found now.
4. **Diagnose** against the real system, read-only: logs, the DB, the failing run, the live URL. A bug gets its chain (symptom → mechanism → cause) before any edit.
5. **Slice** path-disjoint. No tests or CI in the repo → slice one is the smallest real gate, so everything after it lands through tests. Small → do it yourself. Big → hive: a worker for every independent slice, all dispatched in one response; you coordinate, they edit.
6. **Build** primitive-first, failing test first. Before each change, search for who else calls or reads what it touches and what old data it will meet, scripts and jobs included: the break nobody asked about is there.
7. **Gate**: the repo's own full check (from CLAUDE.md, README, `bin/check`, Makefile, package scripts, CI config), once, at the end. Red → fix the cause. Never loosen a lint rule, skip a test, or narrow the gate.
8. **Fresh pass** over the whole diff. First against the request, reread word for word: what would its user still miss? Then as the reviewer who wants to find the bug, and as the person on call tonight: a second run, a failure halfway, the old data, the other caller. Fix what you can make fail. A big change gets a `review` agent that is given the request and the diff, not your summary, because a summary hides what you forgot. Then clean: debug prints, dead code, stray files you made, ignored or generated files staged, tests that test the framework. Re-run the gate if anything changed.
9. **Ship**: branch, commit, push, PR (ready, big is fine, one area), CI to a verdict, fix red, answer threads, merge on green. Deploys on merge → confirm the roll, re-check the original symptom live.
10. **Next slice.** Any done-when item still open → back to step 5 for it.
11. **Close**: issues closed, docs and status.yml true, `git status` on the default branch as clean as you found it, your worktrees and merged branches gone.
12. **Report** in the final-report shape, with the PR table and the `Assumed:` line. No AI reviewer on the repo → one line in Next that adding one would help; never a question, never installed on your own.

No remote or no PR flow → stop at a verified commit and say so. Scope words in the request ("draft", "no PR", "local only") end the run there.
