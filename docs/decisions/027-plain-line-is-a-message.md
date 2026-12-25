# 027 — A plain line is a message; `/goal` and `/feature` are held to done

**Context.** Until 1.7 every line typed at the prompt was a goal: a judge read the result of "what files are here?" as it did that of a day's work, and the prompt told the model to scope, prove and ship. For a question or a small edit that is slow, costs a second model's reading, and is not what the hands of somebody who comes from Claude Code or Codex expect. The owner's words: "normally prompt just works like claude code, only the /goal, and /feature has the judge stuff".

**Decision.** At the prompt, and in `lol "<text>"`, text without a command is a message in a conversation. lol does what it says and stops when the model ends its turn.
- **No judge, no done-when list, no scope list or plan** for it, and no commit, push or PR that nobody asked for. How to work stays the same: read first, run the check that proves a change, root cause, the user's data and changes.
- **It may ask at any time**, with `ask` or in words: whoever types is there. The start phase of [017](017-ask-at-the-start.md) is for runs.
- **Esc stops it, and the next line is the next message.** It is no unfinished run: nothing goes on by itself, at `lol -c` neither.
- **`/goal <text>` is the run a plain line was**: lol sizes it, asks only before its first change, works until the judge calls it met, and takes itself up again. `/feature` is as before. While such a run works or is paused, a plain line is still part of it.
- **`lol -p "<text>"` is a goal**, and `--json` and the GitHub action with it: exit 0 is promised to mean done and verified ([014](014-v1-stability.md)), and nobody is there to say "go on".

This makes `/goal` the seventh command of [003](003-five-commands.md), which had folded it into the plain line.

**Why not the alternatives.**
- *Let lol tell a question from a task and judge only the task*: the same words would sometimes end with a merge and sometimes with an answer. Who types decides, by one word.
- *A setting for the old way*: two behaviours of one line, for good.

**Consequences.** Who relied on a plain line to run to the merge types `/goal` before it. The welcome line, `/help` and the menu under `/` name it. An answer costs what the answer costs.

2026-12-24
