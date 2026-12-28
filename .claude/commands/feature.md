---
description: Take one change in lol from idea to merged — explore, build, prove it with bin/check, one PR, watch it land, never stop early. Use for feature, implement, build it, ship this, fix, goal.
argument-hint: <what you want built or fixed, or a docs/plans/... path>
allowed-tools: Read, Write, Edit, Glob, Grep, Bash, Agent, SendMessage, TaskCreate, TaskUpdate, TaskList, Skill, WebFetch, WebSearch
---

# /feature — idea to merged in lol

**Done means MERGED and re-verified.** A green local gate is not done; an open PR is not done. Report what you verified, never what you assume.

## Goal

$ARGUMENTS

**Zero questions.** Ambiguous → the most defensible reading, stated in the PR body, acted on. Never AskUserQuestion. The only stop: anything that spends money. Do not stop at end of turn while a done-when item is unmet: keep going.

## Steps

1. Restate the goal in one line and write the **done-when** list (each item a command, test or URL).
2. **Distrust the paperwork.** `bin/state` says where main, CI, the PRs and production stand. A plan/status.yml path → check it against `src/`, `docs/` and `git log` first; say which claims were false; resume from `next_step`. A plan dir holds the strategy (`<NN>-*.md`, one per PR) and the problems (`findings/`): start every PR whose `depends_on` in `status.yml` is merged (two ready at once: the second in its own worktree), dispatch its seats at once (brief = its seat row + its findings file + who holds what), land it, start what it unblocked, until the plan is done. A finding's hint is not an order: the seat reads the code, and strikes a wrong row with the reason.
3. Explore read-only in parallel → ranked worklist. Bugs: reproduce and name the root cause before editing.
4. Build primitive-first, failing test first (Catch2, `tests/<module>_test.cpp`, fakes from `tests/support/`).
5. **Prove it**: inner loop `bin/test -L <module>` (or `bin/test --changed`), then `bin/check <paths>` (79 = pass). The full gate is CI's, on every push; one leg of it here: `bin/ci <leg>`. Red → fix the cause; never loosen a warning, a tidy check or a test.
6. Fresh-context cleanup pass over the diff: debug prints, dead code, stray files, tests of the standard library.
7. Branch `<type>/<slug>`, conventional commit, push, one PR (big is fine, one area). Wait with `bin/pr-wait <pr>` (no polling loops) and act on its verdict: **pending** (exit 2) → run it again, same head, no push; **infra** → re-run the jobs with the `gh run rerun` lines `bin/ci-failures <pr>` prints, no push; **failing** → `bin/ci-failures <pr>` for each job's failed steps, cause and repro; fix what the change broke and push, or re-run a job the runner failed; wait; **threads** → `bin/pr-threads <pr> --split owners.json`, fix what needs code (push), answer every thread, `bin/pr-reply <pr> --file <out>/replies --expect <out>`, wait (no push needed when only replies were missing); **green** → `bin/pr-merge <pr>` (the line it prints): it merges only a head built on today's `main`, updating the branch and waiting again when `main` moved, and pins the verified head so a later push fails the merge instead of landing unreviewed; then `git fetch`.
8. Re-check the original symptom on `main`; leave `docs/idea/`, `status.yml` and README true.
9. Report: changed · verified (commands) · PR · deferred + why (never omitted).

## Fan-out rules — restate these to every agent you spawn

Many writers, one builder: ten builds at once were what made big rounds slow.

- **One checkout. No worktrees.** A second branch in flight only under `.claude/worktrees/<name>`.
- **Exclusive file sets.** Two agents never write one file; a signature change pulls its callers into the same set. A file of someone else's: hand over the text and where it goes.
- **A seat checks syntax only:** `bin/check --syntax <its files>` (79 = pass; seconds a file, no build), and `bun test <its files>` for scripts. You build, run the tests (`bin/test --changed`) and hand each red line to its seat.
- **No git in a spawned agent.** You own git, after every agent returned.
- **The scratchpad is shared.** Each seat works in a subdirectory with its own name and deletes only what it made.
- **The final message is the report**: file:line, what changed, what ran, what was left and why.
