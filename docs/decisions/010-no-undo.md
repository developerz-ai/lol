# 010 — No undo

**Context.** lol kept a copy of every file its `edit` and `write` tools changed, under `~/.lol/snap/`, so that `/undo` and the model's `undo` tool could put them back. It took a store with its own records, checks against later edits, cleanup jobs and a list of known limits, and every model step paid for the tool's description. It also never covered what a `bash` command changed. lol is for people who hand over the whole job and look at the result, often with several sessions running: they don't take back single edits.

**Decision.** There is no `/undo`, no `undo` tool and no copy of edited files. What protects the user's work is git:
- lol's work goes on a branch and lands through a PR, so nothing reaches the default branch that a revert can't take back.
- The user's uncommitted work is never the run's to change back: the prompts say so, and a guard refuses the git commands that would throw it away ([09](../idea/09-hygiene.md)).

**Consequences.** When a task needs a change in a file you are also working on, lol builds on what is there: `edit` changes only the text it matched, `write` replaces the whole file, and no copy of the version before is kept. What either one replaces is gone when git does not have it: text in an untracked file, or uncommitted changes in a tracked one. The `write` tool tells the model to read a file before it replaces it and to use `edit` for a partial change. Commit what you want to keep. The session database keeps an unused column (`messages.snapshot_tree`), since dropping it would rewrite every message. A `~/.lol/snap` left by a build from before this decision is neither read nor deleted: remove it by hand.

**Amended: data git never had.** The decision rests on git having the work. It does not have a database that the checkout ignores, and a run has deleted one: `rm -f instance/app.sqlite && flask init-db`, the user's rows gone and no copy anywhere. lol refuses nothing there, since a task may need just that. Instead it copies the checkout's SQLite files to `~/.lol/data/` before a run's first change, deletes the copy when nothing changed, and else names it in the report and keeps it 7 days ([09](../idea/09-hygiene.md#a-copy-of-your-databases)). There is still no `/undo`, no tool for the model and no copy of a file you or lol edit.

2026-12-16, amended 2026-12-23
