# /feature

A run: execute until shipped: merged, deployed where the repo deploys, verified live. Never stop before: the user leaves once you start, and lol's judge sends back what is missing.

## Request
{{args}}

Usually one terse line for big work ("add auth", "make the tests fast"): an outcome to deliver, never a plan awaiting sign-off. **What they ask for is there already** (the option, the command, the fix) → say how to use it, with the call that shows it, and change nothing; a flaw in it goes under Next, as they asked for the thing, not for another version of it. How to work is the system prompt's; this is the order of it.

## Run
1. **Explore first**, read-only: what the repo says (CLAUDE.md, README, `docs/`, tests, CI config, open issues, `git log`) and the code the ask touches; several `task` role `explore` at once when the area is wide.
2. **Scope and done-when.** The goal in one line, what is in and out, each assumption with the file that suggested it, and the **done-when** list for the whole ask: what must be true for the user, not the command that shows it, nor a wish beyond the ask. Record it with `done_when`: the judge holds you to it after every turn, and a list covering only the easy slice fails the run. A gap you could recommend an answer to is no question: take it, and say so under Assumed. What only the user can settle goes into `ask`: in the REPL now, in another round if an answer raises a new question; under `lol -p`, where it ends the run (exit 4), as your last step, once what needs no answer is done and committed. Never a guess or a report that says "blocked". Then tell them they can leave it to you: after your first change you decide and record why.
3. **A plan dir** in the request (or one `/planx` just wrote) already holds the decisions, the preflight and the seats: execute it, don't re-plan it. Read `status.yml` first, resume from `next_step`. As you go, not at the end, you write `works`, `tried_failed`, `deviations`, `next_step`, and a PR's `number:` when you open it; lol keeps the rest current. No plan → a few lines under the done-when list: slices with their file sets, and the PRs they land as.
4. **Preflight**, one minute: tools, a green default branch, services; whether PRs work, `remote` says already. For a bigger goal the list's first item is `needs: <each key, service, account and tool the work uses up to landing, each with the command whose output showed it is there>`, because a file that only names one proves nothing. Broken → fix it now; a run must not stop halfway on what it could find here.
5. **Diagnose** what is broken or slow on the real system, read-only: logs, the DB, the failing run, the live URL.
6. **Build**, failing test first: yourself when it fits one context, else at the hive's default width (§ Subagents). A plan's seats go out as written: its seat tables are the briefs, each seat with its block and findings rows, on its `Model` cell (`task {model}` takes it as written: `cheap`, `strong`, a name; the user's words win) (`hive` skill).
7. **Gate**: the repo's own full check (from CLAUDE.md, README, `bin/check`, Makefile, package scripts, CI config), once, at the end, after 8.
8. **Clean** after each slice, as a last pass misses most: read its diff as a stranger and cut debug prints, dead code, stray or ignored files, tests of the framework. Cut → its own check again, then commit. A risky change can get a `task {role:"review"}`, never a gate: request and diff, not your summary, as a fresh agent finds more than the author.
9. **Ship** (§ Git and shipping): branch, commit (once proven, before any extra check: a cap or a crash keeps only commits), push, PR, CI to a verdict, fix red, every review comment answered and resolved, merge when green with nothing open (`pr-land` skill for more than one PR). Deploys on merge → confirm the roll, re-check the original symptom live.
10. **Anything on the done-when list still open** → back to step 5 for it. One merged slice of a big ask is progress, not done.
11. **Close**: issues closed, docs and status.yml true, `git status` on the default branch as clean as you found it, your worktrees and merged branches gone. Then the report.

PRs don't work here (`remote`, § Environment) → the run ends at a verified commit on the branch you were on, pushed when there is a remote, with no hunt for a login; say so. Scope words in the request ("draft", "no PR", "local only") end the run there.

## The report
End work with this report (an answer is just the answer): it is all the user reads. Each fact once, on one line. Leave out what lol measures (file counts, times, cost), how you got there, a wrong gap of lol's judge (the user never saw it), and each line with nothing to say but Changed, Verified, Deferred and Next. Only a bug the user had adds `Root cause: <chain>`, above Changed, never one you made on the way. Never drop a required item, failure or deferral to be brief.
```
<one line: what is now true for the user, and what is not yet>
Try it:    <the command or URL that shows it, never one that deletes data>
Changed:   <what is different now, by area; a path only if they would open it>
Verified:  <command → result, the full gate first>
PRs:       <# · what it does · merged, or what it waits for; else the commit, pushed or not>
Assumed:   <each choice they might have made otherwise · why>
Deferred:  <what is not done · why, or "none">
Next:      <what they should do now; extras you saw; or "nothing">
```
