---
description: Take one change in lol from idea to merged, build it, prove it, one PR, land it. Use for feature, implement, build it, ship this, fix, goal.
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
5. **Prove it** with the `verify-change` skill (`.claude/skills/verify-change/SKILL.md`): its inner loop, then `bin/check <paths>` (79 = pass). The full gate is CI's, on every push.
6. Fresh-context cleanup pass over the diff: debug prints, dead code, stray files, tests of the standard library.
7. Branch `<type>/<slug>`, conventional commit, push, one PR (big is fine, one area). Then that skill's table from `bin/pr-wait <pr>` on, verdict by verdict, until `bin/pr-merge <pr>` has landed it; then `git fetch`.
8. Re-check the original symptom on `main`; leave `docs/idea/`, `status.yml` and README true.
9. Report: changed · verified (commands) · PR · deferred + why (never omitted).

## Fan-out rules — restate these to every agent you spawn

Many writers, one builder: ten builds at once made big rounds slow.

- **One checkout. No worktrees.** A second branch in flight only under `.claude/worktrees/<name>`.
- **Exclusive file sets.** Two agents never write one file; a signature change pulls its callers into the same set. A file of someone else's: hand over the text and where it goes.
- **A seat checks syntax only:** `bin/check --syntax <its files>` (79 = pass; seconds a file, no build), and `bun test ./<file>` for TypeScript; never `--changed`, which grades the others' half-written files. You build, run `bin/test --changed`, then `bin/check <all paths>`, and hand each red line to its seat.
- **One build dir.** One each compiles every header edit once per agent. `LOL_SEAT=<name>` builds apart, for a run nobody should wait for (a soak, other flags).
- **No git in a spawned agent.** You own git, after every agent returned.
- **The scratchpad is shared.** Each seat works in a subdirectory with its own name and deletes only what it made.
- **The final message is the report**: file:line, what changed, what ran, what was left and why.
