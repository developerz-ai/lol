# 007 — lol merges when CI is green and every review thread is resolved, with admin only past a rule no agent can satisfy

**Context.** A dev hands a task over and leaves. Two nets catch lol's mistakes while nobody watches: the repo's CI, and the AI reviewer on its PRs. A big task lands many PRs in a row, so an agent that reads a refusal as an obstacle would bypass the very checks the owner set up. But review bots also run out of quota, get rate limited, skip a PR or never start. The first version then stopped at `stalled` until the user asked for the merge in so many words (`admin` plus a `waiver` line): with nobody there, the run ended with finished work unmerged.

**Decision.**
- lol never merges past a protection rule. A failing check, requested changes, an open thread, a missing required review or anything else GitHub blocks is a signal to fix, or to report. The tool never passes `--admin` to `gh`, and no argument or CLAUDE.md line changes that.
- When everything else is green, GitHub allows the merge, and the review bot did not come within 15 minutes or said it will not review, lol reviews the diff itself with a fresh agent, fixes what matters and merges. The merge names the head that was reviewed, so a push after the review needs a look again.
- The report says that lol reviewed it itself, and which bot did not come and why. Nobody should take it for the bot's review.

**Why not keep asking.** A bot's review is not a rule of the repo unless GitHub requires it, and then GitHub still blocks the merge. An independent review by another agent is a real net; a run that stops at night is none.

**Consequences.**
- A repo whose protection needs a review stops at "reported, blocked"; the owner approves or merges.
- A repo that wants the bot's review before every merge says so to GitHub (a required check or review), not to lol.
- `reviewed` is the agent's word. The judge sees whether a review agent ran.

**Changed 2026-12-16.** Replaces "admin merge is opt-in": `admin` and `waiver` are gone.

**Changed 2026-12-18.** Replaces "never `--admin`" and the wait for a review bot, above.
- **Merge = CI green and every existing review thread answered and resolved.** A comment outside a thread that nobody answered is shown once instead of merging. No review or approval is required to merge, and lol no longer waits 15 minutes for a bot nor reviews the diff itself in its place. A review that did come (a bot's or a person's) is answered and resolved like any thread.
- When those gates pass and a protection rule still blocks the merge (a required approval, say), lol merges with `gh pr merge --admin` if the user has admin permission on the repo; without it, the run reports "blocked" with the rule.
- Admin never gets past a red or pending check, an open thread or requested changes. The merge pins the head sha, so a push after the checks needs them again. The report names the rule that was bypassed.
- Why: a dev hands the work over and leaves. Once lol's own gates have passed, a rule only a human can satisfy would end the run with finished work unmerged. A repo that must not be merged that way keeps the user without admin rights, or makes it a required check.
- So the first consequence above now reads: a repo whose protection needs an approval is merged by an admin user's lol once the gates pass, and reported as such.

**Changed 2027-01-01.** The same bar for the shell, and one way past it.
- `gh pr merge` in bash merged a PR right after `pr` had said that a check failed, as no rule of the branch stood against it: the promise above was kept by one of two doors. The shell's is closed: the guard names `pr_write merge` ([09](../idea/09-hygiene.md)).
- A user who wants a red PR merged types one exact line, `merge #7 although it is red` (or `although its review is open`, or both), and nothing else with it. lol reads that line, never a model's account of it: an argument such as the `waiver` of the first version is filled in by whoever wants to be done.
- Why no other words: the first draft read English ("merge it even though CI is failing"), and took "I don't want you to merge it although it is red", "will you merge it even if CI is red?" and a pasted mail for a yes. A yes that is guessed wrong merges; a line that is not understood costs one more line, which the refusal spells out.
- It holds until the user types anything else, and is not stored with the run.

2026-12-15
