# 007 — Admin merge is opt-in, never the default

**Context.** `pr_merge` takes `admin: true`, which bypasses branch protection. [15 § 3b](../idea/15-contracts.md) allowed it "when the repo's CLAUDE.md or the user allows it", while [04 § Limits](../idea/04-commands.md) said a refused merge is "never forced with admin flags". A big task lands many PRs in a row, so an agent that reads a protection refusal as an obstacle would bypass the very checks and reviews the owner set up to catch it.

**Decision.** lol never merges past a protection rule on its own. A refusal (a failing required check, a missing review) is a signal to fix: fix the check, answer or wait for the review. `pr_write {action: "merge", admin: true}` waives exactly one thing: the review of a bot that had 15 minutes and never reviewed this head (verdict `stalled`). It holds only when the user, told which review is missing, explicitly asks to merge without it, and only for the PR, head and bots they were shown (the status's `waiver` line). A red check, an open review thread, a missing human review or anything else GitHub blocks is never waived, and the tool never passes `--admin` to `gh`. The final report says which review was missing and why. Yolo ([002](002-yolo-only.md)) means lol never asks; it does not mean lol overrides the owner's gates.

**Consequences.** A repo whose protection needs a human review stops the merge at "reported, blocked"; the owner approves or merges it themselves. A CLAUDE.md cannot opt in: a standing waiver would cover heads nobody looked at.

**Corrected 2026-12-16.** The first version also let a CLAUDE.md on the default branch opt in to bypassing a required review. That was never built, and the merge tool is deliberately narrower ([15 § 3b](../idea/15-contracts.md)), so the text now says what lol does.

2026-12-15
