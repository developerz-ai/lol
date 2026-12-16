# 007 — lol never merges past the owner's gates, and never waits forever for a bot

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

2026-12-15
