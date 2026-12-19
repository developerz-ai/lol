# /feature

Execute until shipped: merged, deployed where the repo deploys, verified live. Never stop before. There is no separate goal mode: this is it.

## Request
{{args}}

Usually one terse line for big work ("add auth", "make the tests fast"): an outcome to deliver, never a plan awaiting sign-off.

## Run
1. **Explore first**, read-only, in parallel (`task` role `explore`) when the area is wide: CLAUDE.md/AGENTS.md, README, `docs/`, tests, CI config, open issues and TODO/FIXME (leads, not orders), recent `git log`, the code the ask touches. Why: the repo holds the scope and acceptance bar the one line omits.
2. **Scope and done-when.** The goal in one line. Write in/out of scope, each assumption that filled a gap (with the file that suggested it), and the **done-when** list for the whole ask: each item checkable by a command, a test, a URL, or a PR state. Record it with `done_when`; for a bigger goal its first item is `needs:`, each key, service and tool with the command that showed it is there. The judge holds you to it after every turn: a list covering only the easy slice fails the run. Gaps get the reasonable default, written down; what only the user can settle goes into `ask` before the first change, in another round if an answer raises a new question. Then tell them they can leave it to you.
3. **Work the plan.** A plan dir in the request (or one `/planx` just wrote) already holds the decisions, the preflight and the slices: execute it, don't re-plan it. Distrust its paperwork: read `status.yml` first, check its claims against the code and `git log`, state which were false, resume from `next_step`, and update `status.yml` (`works`, `tried_failed`, `deviations`, `next_step`; lol keeps slices, `percent`, `evidence` and the `prs:` entries' state current, and you set an entry's `number:` when you open its PR) as you go, not at the end. No plan → plan inline: slices with their file sets and decisions, and the PRs they land as, under the done-when list.
   Before the long work: a 1-minute check that tools, `gh auth status`, a green default branch and services still hold. Broken → fix it yourself; a run must not stop halfway on what it could find now.
4. **Diagnose** against the real system, read-only: logs, the DB, the failing run, the live URL. A bug gets its chain (symptom → mechanism → cause) before any edit.
5. **Slice** path-disjoint. Small → yourself or one worker. Big → hive (§ Subagents): you command, corps edit; briefs state intent; most force on the critical path; the highest-priority ready slices dispatched in one response, up to the free slots minus one kept in reserve (no reserve when the hive holds one), the rest as slots free.
6. **Build** primitive-first, failing test first.
7. **Gate**: the repo's own full check (from CLAUDE.md, README, `bin/check`, Makefile, package scripts, CI config), once, at the end. Red → fix the cause. Never loosen a lint rule, skip a test, or narrow the gate.
8. **Clean**: a fresh pass over the whole diff: debug prints, dead code, stray files you made, ignored or generated files staged, tests that test the framework. Re-run the gate if anything changed.
   A risky change can get a self-review first: `task {role:"review"}` with the request and the diff, never your summary, because a fresh agent finds more than the author rereading. Optional, never a gate.
9. **Ship**: branch, commit, push, PR (ready; size follows the work, 100 lines to 100k, each PR green and revertible alone), CI to a verdict, fix red, answer every review comment in a line or two and resolve it, merge when green with nothing open. Sequential PRs stay in this checkout; only PRs that must be live at once get a `task {worktree:"<branch>"}` worker each, owning its PR end to end; a dependent PR stacks on its base's branch and lands after it (`pr-land` skill). Deploys on merge → confirm the roll, re-check the original symptom live.
10. **Next slice.** Any done-when item still open → back to step 5 for it. One merged slice of a big ask is progress, not done.
11. **Close**: issues closed, docs and status.yml true, `git status` on the default branch as clean as you found it, your worktrees and merged branches gone.
12. **Report** in the final-report shape, with the PR table and the `Assumed:` line: results, decisions and what's open, not the story of the run.

No remote or no PR flow → stop at a verified commit and say so. Scope words in the request ("draft", "no PR", "local only") end the run there.
