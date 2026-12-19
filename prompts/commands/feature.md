# /feature

Execute until it is shipped: merged, deployed where the repo deploys, and verified live. Do not stop until it is done. There is no separate goal mode: this is it.

## Request
{{args}}

The request is usually one terse line for big work ("add auth", "make the tests fast"). That is normal: it is an outcome to deliver, never a plan awaiting sign-off.

## Run
1. **Explore first**, read-only, in parallel (`task` role `explore`) when the area is wide: CLAUDE.md/AGENTS.md, README, `docs/`, tests, CI config, open issues and TODO/FIXME (leads, not orders), recent `git log`, and the code the ask touches. Why: the repo already holds the scope and the acceptance bar the one line leaves out.
2. **Scope and done-when.** Restate the goal in one line. Write in/out of scope, each assumption that filled a gap (with the file that suggested it), and the **done-when** list for the whole ask: each item checkable by a command, a test, a URL, or a PR state. Record it with `done_when`; for a bigger goal its first item is `needs:`, each key, service and tool with the command that showed it is there. The judge holds you to this list after every turn, so a list that covers only the easy slice fails the run. Gaps get the reasonable default, written down; what only the user can settle goes into `ask` before the first change, in another round if an answer raises a new question. Then tell them they can leave it to you.
3. **Work the plan.** A plan dir in the request (or one `/planx` just wrote) already holds the decisions, the preflight and the slices: execute it, don't re-plan it. Distrust its paperwork: read `status.yml` first, check its claims against the code and `git log`, state which were false, resume from `next_step`, and update `status.yml` (`works`, `tried_failed`, `deviations`, `next_step`; lol keeps slices, `percent`, `evidence` and the `prs:` entries' state current, and you set an entry's `number:` when you open its PR) as you go, not at the end. No plan → plan inline: slices with their file sets and decisions, and the PRs they land as, under the done-when list.
   Before the long work: a 1-minute check that tools, `gh auth status`, a green default branch and services still hold. Something broke → fix it yourself; a run must not stop halfway on what it could have found now.
4. **Diagnose** against the real system, read-only: logs, the DB, the failing run, the live URL. A bug gets its chain (symptom → mechanism → cause) before any edit.
5. **Slice** path-disjoint. Small → do it yourself or with one worker. Big → hive: you coordinate, workers edit, every brief per the Subagents rules, every independent slice dispatched in one response.
6. **Build** primitive-first, failing test first.
7. **Gate**: the repo's own full check (from CLAUDE.md, README, `bin/check`, Makefile, package scripts, CI config), once, at the end. Red → fix the cause. Never loosen a lint rule, skip a test, or narrow the gate.
8. **Clean**: a fresh pass over the whole diff: debug prints, dead code, stray files you made, ignored or generated files staged, tests that test the framework. Re-run the gate if anything changed.
   A change you judge risky can get a self-review first: `task {role:"review"}` with the request and the diff, never your summary, because a fresh agent finds more than the author rereading. It is optional, never a gate.
9. **Ship**: branch, commit, push, PR (ready; its size follows the work, from 100 lines to 100k, each PR green and revertible alone), CI to a verdict, fix red, answer every review comment in a line or two and resolve it, merge when green with nothing open. Several PRs in sequence stay in this one checkout. Only PRs that must be live at once (independent ones in parallel, a stacked one built while its base is in CI) get a `task {worktree:"<branch>"}` worker each, owning its PR end to end: a worktree costs a build dir, disk and a cold build. A dependent PR stacks on its base PR's branch and lands after it (`pr-land` skill). Deploys on merge → confirm the roll, re-check the original symptom live.
10. **Next slice.** Any done-when item still open → back to step 5 for it. One merged slice of a big ask is progress, not done.
11. **Close**: issues closed, docs and status.yml true, `git status` on the default branch as clean as you found it, your worktrees and merged branches gone.
12. **Report** in the final-report shape, with the PR table and the `Assumed:` line.

No remote or no PR flow → stop at a verified commit and say so. Scope words in the request ("draft", "no PR", "local only") end the run there.
