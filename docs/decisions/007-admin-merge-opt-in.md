# 007 — Admin merge is opt-in, never the default

**Context.** `pr_merge` takes `admin: true`, which bypasses branch protection. [15 § 3b](../idea/15-contracts.md) allowed it "when the repo's CLAUDE.md or the user allows it", while [04 § Limits](../idea/04-commands.md) said a refused merge is "never forced with admin flags". A big task lands many PRs in a row, so an agent that reads a protection refusal as an obstacle would bypass the very checks and reviews the owner set up to catch it.

**Decision.** lol never uses admin or force-merge flags by default. A protection refusal (a failing required check, a missing review) is a signal to fix: fix the check, answer or wait for the review. `admin: true` is allowed only when the repo's CLAUDE.md or the user's ask explicitly allows it, and the final report then says that the merge bypassed protection and why. Yolo ([002](002-yolo-only.md)) means lol never asks; it does not mean lol overrides the owner's gates.

**Consequences.** A repo whose protection needs a human review stops the merge at "reported, blocked" unless its CLAUDE.md opts in. Owners who want lol to land through protection say so once in CLAUDE.md. The `admin` argument stays in the tool contract for them.

2026-12-15
