# 024 — A race: several models on one item, graded by a command lol runs

**Context.** An item that is stuck got one more try, on the strongest model. Tries at the same ask differ, and lol can reach every vendor, so several at once are worth having. But an agent's own "passed" is no grade, and a second model that reads three reports only compares claims.

**Decision.**
- `task {worktree: "parser", model: "a, b, c", check: "<command>", prompt}` gives one brief to two to four models, each alone in a worktree of its own from the same commit, on branches `lol/parser-1`, `-2`, … (the first numbers nobody has).
- When an agent ends, lol runs `check` in its worktree, behind the heavy queue like any build, and ranks them: green before red; of greens one that took lines out of what the check runs, changed nothing or left files uncommitted comes after the others; then the check that is clearly faster (1.2 times and half a second; quick ones are timed three times more, in turns), else the smaller diff.
- Once one is green the others have as long again as it took, at least two minutes. Then they are stopped, and graded all the same.
- Main gets one mail with one table, whatever failed. It reads the diffs, merges one and carries over what the others did better. lol merges nothing.
- **An entrant's commits stay on this machine.** It has no `pr_write` and no `mcp`; what it runs cannot push, out of a script either (a git setting in its environment sends every push to a remote helper nobody has), and `gh` has no login there.
- An entrant has no stand-in: one whose model is down has no result. Another model in its place would be an entrant twice.
- It runs when the user asks for it, or when an item failed twice and a command can grade it. Never by default: it costs one attempt per model.
- With no other worktree live a race may pass [015](015-worktree-workers.md)'s cap, up to four: its heavy commands queue anyway.

**Why not the alternatives.**
- *A command or a flag:* words choose ([003](003-five-commands.md)).
- *A model as the referee:* it reads claims; a command gives an exit code.
- *The first green wins:* the check is only as good as its author. Where a second green behaves differently, one of them is wrong, and that is worth the wait.
- *Checking the base first:* the skill has main see the check red before it starts, and a green without a change is told as what it is.

**Consequences.** One field more in the tool block and one skill. Without a command that can grade there is no race. The others' worktrees go to the trash a day later once they are clean ([06](../idea/06-worktrees-and-queues.md)); one with uncommitted work stays, and so does the one that was ahead until main has taken its work. Branches are never deleted. Not covered: a script that pushes to a remote with a `pushurl` of its own (a `git push` on the command line itself is stopped there, too), and an agent that sets out to undo its environment. An entrant that fetches private code with `gh`'s login cannot.

2026-12-23
