---
name: race
description: Several models build one item side by side, lol grades each with a command, the best is kept. Use for "race 3 models", "try it with several models", or an item that failed twice and a command can grade.
---
A race costs one attempt per model. It pays when a command can tell the attempts apart: a hard bug, a speed-up, a parser. Not for a rename, docs or taste.
1. **The check first**: one command that exits 0 only when the item is done. See it red here, commit it: every model starts from HEAD and sees nothing uncommitted. For speed: a benchmark that also exits 1 when the output differs from the old one; lol times it.
2. **Start**: one `task {worktree: "<item>", model: "<a>, <b>, <c>", check, prompt}`. The models the user named; else three of different families from your staff list; one family → its best model, named three times. The prompt says what must be true and what you know for a fact, never your own approach: that makes three copies of it.
3. End your turn. lol runs the check in each worktree itself and mails you one table, best first.
4. **Pick by evidence**: read every green diff. Where two behave differently on one input, one of them is wrong: run that input on both. A green that took lines out of the check, or changed nothing, proves nothing.
5. **Take it**: `git merge --squash lol/<item>-<n>`, carry over what the others did better (a case, a test), run the check and the gate here, commit. Then `git worktree remove .claude/worktrees/<item>-<n>`, without --force: a refusal means work nobody committed. Its branch stays, and lol clears the others' worktrees itself.
6. **None green**: what stopped all of them is the finding. Change the item or the check; never the same race twice.
In the report, under Assumed: who won, and by what number.
