# 024 — What lol remembers of a repository is measured, and expires

**Context.** In 17 real runs, 14 % of the time went into finding out what the machine and the repository have: which gate, how long it takes, which linter is not installed. The next run in the same place found it out again.

**Decision.** At the end of a run lol keeps, per repository, one row of `lol.db` with what tool results proved, and puts it as one line into the environment block of the next session ([07](../idea/07-storage.md) § What lol remembers of a repository):
- **the checks that run all of something**, with how each ended and how long it takes;
- **a check that is flaky**: it ended both ways on the same files with no command in between;
- **the commands that took a minute or more**;
- **the programs somebody asked for that are not on `PATH`**.

A newer result takes the place of an older one. What nobody sees again goes after 14 or 30 days, and `PATH` is looked at again at every start. The line has 600 bytes at most (about 150 tokens), stands in main's requests only, and is read once per session: the cached prompt stays the same to the byte.

Never kept: a command with a variable, a URL, a word that a password or a key goes with, a long random word, or a path outside the repository; one over 120 bytes; and nothing at all that a model wrote about the repository.

**Why not the alternatives.**
- *Notes the model writes:* nobody checks them, and a wrong one is believed for ever. A measured fact that is wrong by now costs one call, whose result replaces it.
- *A file in `.claude/`:* times and missing tools belong to one machine, not to the repository. What holds for everybody goes into `CLAUDE.md`, by `/init`.
- *A command to show or forget it:* it is one line, and it corrects itself.
- *Showing it to the judge:* that a check was green last week is no evidence of this run.

**Consequences.** Nothing new to type. A linked worktree shares the row of its main checkout, so what a run in `lol -w` learned outlives the worktree. Two lols in one repository write by compare-and-swap and lose none of each other's facts. A row of a newer lol is left alone.

2026-12-23
