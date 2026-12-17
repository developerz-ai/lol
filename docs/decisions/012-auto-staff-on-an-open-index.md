# 012 — Auto staff picks models on Epoch's open index, with the quality as the floor

**Context.** The owner wants lol to pick models by itself, weighing intelligence against cost, with other families where an independent view helps: "a user starts with a meh model, uses a smarter model to plan then meh-cheap models to code", "but also good etc". Price alone says little about capability (dear models can be old ones), and [02](../idea/02-providers-and-profiles.md) forbids hard-coded model names. So lol needs a capability number that is current, public, and allowed to be used for this.

What was checked on 2026-12-16:

| Source | Finding |
|---|---|
| Artificial Analysis, also as republished in OpenRouter's model list | its data terms (v1.1) forbid raw scores in a customer-facing product and use for "model/provider selection guidance" without written consent; whether they reach OpenRouter's copy is unclear. **Not used** |
| Epoch Capabilities Index, `https://epoch.ai/data/eci_scores.csv` | CC BY 4.0, 33 KB, no key, ETag, newest entry 2026-12-11, an interval with every score. **Used** |
| models.dev (MIT) | prices, limits, status, family; no score. Used for those |
| SWE-bench Verified, Aider polyglot, and the coding sets in Epoch's archive | too old or too few current models for a coding score |

**Decision.**
- Capability = Epoch's index, fetched from them without a key and without anything about the user, at most every 6 h, only when auto staff needs it. Credit wherever the score shows: `scores: Epoch AI, CC BY 4.0`.
- The index is general capability, **not** a coding score. Two models are equal when each score lies inside the other's interval. Overlapping intervals would be too loose a test: they would make models equal that nobody would swap.
- A model without a score is never picked automatically. Words still reach it.
- Quality is the floor and cost is optimised above it: "cheap" is the cheapest model that clears the role's floor. Floors are distances from the best score in the index, so they move with the field instead of ageing in the code.
- `main` is the default, not the ceiling: a plan may go to a smarter model than main, within limits in dollars.
- Models that say they use what is sent to them are never picked, whatever their price. OpenRouter's `data_collection: "deny"` goes with every picked request as well, but is not enough alone: on 2026-12-16 it still let a request through to a model sold "in exchange for allowing" that use.
- If the index goes away or changes its format, every role is back on main, and one log line says so.

**Consequences.**
- About 40 % of the tool-calling models on OpenRouter have a score; some good ones do not, and lol will not pick them by itself.
- The index can mislead for a role. The runs in `evals/results/` are the check, and the floors are constants to change with evidence.
- Two rules are assumptions, not measurements: that a judge of another family sees more, and that a stuck thread does better with one.
- One more host is contacted, by users who use auto staff.

2026-12-16
