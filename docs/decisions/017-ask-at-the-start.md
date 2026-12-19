# 017 — Ask at the start, as often as it takes; without a user, stop and say what is missing

**Context.** [002](002-yolo-only.md) allowed one screen of up-front picks, once per run, in the REPL only; `-p`, `--json` and subagents had no `ask`, and a woken or continued run took the recommended options. Two things went wrong with that. One screen is often not enough: an answer (no, not the router; yes, a coding plan) raises the next question, and the model then guessed it. And a headless run that lacks something only a person has (a credential, a service, a decision the repo cannot settle) guessed too, and a script got a confident report built on a guess. The owner's words: "not just ask once, even multiple times, but at the start if in REPL. in -p if stuff not there or it cannot figure out it stops". Main is mostly an orchestrator: it is the one agent that talks to the user, plans, spawns and directs workers, reads their reports and decides. And lol is measured by shipped, verified work per dollar and per hour of the dev's attention ([00](../idea/00-thesis.md) § Principles 1): a guess the dev must undo, or a question that parks a run for hours, costs both.

**Decision.**
- **REPL: any number of rounds, during the start phase only.** Main may call `ask` again and again while it has changed nothing. The start phase ends at main's first change, by the classification that already marks a run's work as begun (`app/tool_facts` `changes_something`): an `edit` or `write`, `pr_write`, a `task` of any role but `explore`, or a `bash` line that branches, commits, pushes, merges or opens or merges a PR. Reads, `grep`, `glob`, `web`, MCP listings, `set_models`, `done_when`, a look-around `bash` (`git log`, `gh auth status`) and `ask` itself keep it open. After it, `ask` is refused with a short error: decide, and say why in the report. The start phase is stored with the run (`run_json` `begun`), so a run that had changed something stays past it when it goes on after Esc or in a later lol; one that had not may still ask.
- **No user at the keyboard (`-p`, `--json`, a run woken by background news): `ask` ends the run.** It never blocks and never takes the first options. The run stops with exit `4` (needs input), the questions with their options on stdout (and an `ask` event in `--json`), and the way on: `lol -c -p "<answers>"`. The run is kept paused: that line continues it with the questions and the answers in its context. In headless mode this holds after the start phase too: a gap is asked, never guessed.
- **Workers never ask.** A subagent's `ask` is refused: report the gap to main (`Status: blocked`, the question under `Not done`). Main then asks (REPL, start phase), stops (headless), or decides (REPL after its first change).
- **`ask` stays in main's tool block in every mode**, and is refused rather than removed after the start phase: the tool block is part of the cached prompt prefix and stays byte-stable for a run.
- A line typed while a run works still reaches the model as before.
- With the same theme (main orchestrates, workers do the work), `task` takes `thinking: off | low | medium | high` for the agent it starts or follows up: low for mechanical work (renames, moving code, running gates), high for design, debugging and review. Unset, the default follows the model's tier and the role ([02](../idea/02-providers-and-profiles.md) § Reasoning): a smart model thinks little (low; medium for judge, plan and review), a cheap one a level more, because that is where each gives the most per dollar ([00](../idea/00-thesis.md) § Principles 1). A model that cannot reason ignores it, and the result says so. The A/B of the reasoning default is still pending.

**Why not the alternatives.**
- *Keep one screen:* the second question gets guessed, and a guess the user must undo costs more than a second screen at the start, when they are still there.
- *Ask any time:* the user leaves once the work starts; a question mid-run parks it for hours (002's reason stands).
- *Headless takes the first options:* a script cannot tell a guess from a decision. Exit `4` is a plain signal a pipeline can act on.
- *A read-only allowlist for `bash`:* the existing classification is tested and already drives the "work begun" fact; a second list of read-only commands would drift from it.

**Consequences.**
- A REPL run may show several screens of picks before its first change, each with its 60 s default.
- Exit code `4` is added to the stable set of [014](014-v1-stability.md); `--json` gains the `ask` event.
- A `bash` line that writes files without git (`sed -i`, `rm`) does not end the start phase: the classification only knows git and PR verbs. An `ask` after such a line still reaches the user; cheap, and the line is visible in the transcript.
- `-p` runs now carry `ask` in their tool block too (one more tool in every main request).
- `prompts/system.md` tells main to ask before its first change, again if an answer raises a new question, and under `lol -p` to ask rather than guess; a worker's reported gap is main's to ask. It stays within its 16,000-byte budget: the one-`ask` rules it replaces and a hands-off line folded into "explicit instructions are final" paid for it. `prompts/subagent.md` tells workers to report the gap to main.
- `thinking` costs a short enum in the `task` schema, within the tool-block budget.

2026-12-19
