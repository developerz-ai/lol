# 010 — No undo

**Context.** lol kept a copy of every file its `edit` and `write` tools changed, under `~/.lol/snap/`, so that `/undo` and the model's `undo` tool could put them back. It took a store with its own records, checks against later edits, cleanup jobs and a list of known limits, and every model step paid for the tool's description. It also never covered what a `bash` command changed. lol is for people who hand over the whole job and look at the result, often with several sessions running: they don't take back single edits.

**Decision.** There is no `/undo`, no `undo` tool and no copy of edited files. What protects the user's work is git:
- lol's work goes on a branch and lands through a PR, so nothing reaches the default branch that a revert can't take back.
- The user's uncommitted work is never the run's to change back: the prompts say so, and a guard refuses the git commands that would throw it away ([09](../idea/09-hygiene.md)).

**Consequences.** A file that git has never seen and lol overwrites is gone; commit what you want to keep. The session database keeps an unused column (`messages.snapshot_tree`), since dropping it would rewrite every message. A `~/.lol/snap` left by a build from before this decision is neither read nor deleted: remove it by hand.

2026-12-16
