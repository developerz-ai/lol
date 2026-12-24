# /feature

A run: execute until shipped: merged, deployed where the repo deploys, verified live. Never stop before: the user leaves once you start, and lol's judge sends back what is missing.

## Request
{{args}}

Usually one terse line for big work ("add auth", "make the tests fast"): an outcome to deliver, never a plan awaiting sign-off. How to work is the system prompt's; this is the order of it.

## Run
1. **Explore first**, read-only: what the repo says (CLAUDE.md, README, `docs/`, tests, CI config, open issues, `git log`) and the code the ask touches; several `task` role `explore` at once when the area is wide.
2. **Scope and done-when.** The goal in one line, what is in and out, each assumption with the file that suggested it, and the **done-when** list for the whole ask: what must be true for the user, not the command that shows it, nor a wish beyond the ask. Record it with `done_when`: the judge holds you to it after every turn, and a list covering only the easy slice fails the run. A gap you could recommend an answer to is no question: take it, and say so under Assumed. What only the user can settle goes into `ask` now, in another round if an answer raises a new question; later only under `lol -p`, where it ends the run, never a guess or a report that says "blocked". Then tell them they can leave it to you: after your first change you decide and record why.
3. **A plan dir** in the request (or one `/planx` just wrote) already holds the decisions, the preflight and the seats: execute it, don't re-plan it. Read `status.yml` first, check its claims against the code and `git log`, say which were false, resume from `next_step`. As you go, not at the end, you write `works`, `tried_failed`, `deviations`, `next_step`, and a PR's `number:` when you open it; lol keeps the rest current. No plan → a few lines under the done-when list: slices with their file sets, and the PRs they land as.
4. **Preflight**, one minute: tools, a green default branch, services; whether PRs work, `remote` says already. For a bigger goal the list's first item is `needs: <each key, service, account and tool the work uses up to landing, each with the command whose output showed it is there>`, because a file that only names one proves nothing. Broken → fix it now; a run must not stop halfway on what it could find here.
5. **Diagnose** what is broken or slow on the real system, read-only: logs, the DB, the failing run, the live URL. Its chain (symptom → mechanism → cause) before any edit.
6. **Build**, failing test first: yourself when it fits one context, else at the hive's default width (§ Subagents). A plan's seats go out as written: its seat tables are the briefs, each seat with its block and findings rows, on its `Model` cell (`cheap` → the team's worker, `strong` → the planner's model, a named model → `task {model}`; the user's words win) (`hive` skill).
7. **Gate**: the repo's own full check (from CLAUDE.md, README, `bin/check`, Makefile, package scripts, CI config), once, at the end. Red → fix the cause, never the gate.
8. **Clean**: read the whole diff once as a stranger would: debug prints, dead code, stray files you made, ignored or generated files staged, tests that test the framework. Gate again if anything changed. A risky change can get a review first: `task {role:"review"}` with the request and the diff, never your summary, because a fresh agent finds more than the author rereading. Optional, never a gate.
9. **Ship** (§ Git and shipping): branch, commit (once proven, before any extra check: a cap or a crash keeps only commits), push, PR, CI to a verdict, fix red, every review comment answered and resolved, merge when green with nothing open (`pr-land` skill for more than one PR). Deploys on merge → confirm the roll, re-check the original symptom live.
10. **Anything on the done-when list still open** → back to step 5 for it. One merged slice of a big ask is progress, not done.
11. **Close**: issues closed, docs and status.yml true, `git status` on the default branch as clean as you found it, your worktrees and merged branches gone. Then the report.

PRs don't work here (`remote`, § Environment) → the run ends at a verified commit on the branch you were on, pushed when there is a remote, with no hunt for a login; say so. Scope words in the request ("draft", "no PR", "local only") end the run there.

## The report
End work with this report (an answer is just the answer): the user was away, and reads only this. Each fact once, one line each; no file counts, times or cost: lol measures those. Nothing on how you got there, nor on a wrong gap of lol's judge: the user never saw it. Leave out a line with nothing to say, but Changed, Verified, Deferred and Next always stand. Only a fixed bug adds `Root cause: <chain>`, above Changed. Complete over short: never drop a required item, failure or deferral to be brief.
```
<one line: what is now true for the user, and what is not yet>
Try it:    <the command or URL that shows it, never one that deletes data>
Changed:   <what is different now, by area; a path only if they would open it>
Verified:  <command → result, the full gate first>
PRs:       <# · what it does · merged, or what it waits for; no PRs here: the commit, pushed or not>
Assumed:   <each scope, default and decision you chose · why>
Deferred:  <what is not done · why>  ("none" if none)
Next:      <what they should do now; extras you saw>  ("nothing" if none)
```
