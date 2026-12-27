# 016 — Failover: a model ref takes a fallback list, in words or in the config

**Context.** The router has carried a target list since v0.1 (retry before the first byte, then the next target, then the error; never across profiles), but every router was built with one target, so a provider that went down stopped the role until it came back. An outage is the most common reason a long unattended run stands still. A failover needs a way for the user to say which model stands in for which, and CLAUDE.md asks for a decision record before a new concept or config key.

**Decision.**
- **Words, not a flag.** `/model glm 5.1, then openrouter/z-ai/glm-5.1` (and the same words in `-m` or a command file's `model:`) makes the first ref the model and the rest its fallbacks, in order. The separator is ` then `, with or without a comma; each part resolves like any other name (exact, then fuzzy). Words for a ref replace its list; a name without `then` leaves it as it is. The words are resolved first and applied only after the switch to the first ref succeeded. They last for this lol process: the saved default is the first ref alone, and the reply says "fallbacks: this session only" (the config's `[fallback]` is what lasts).
- **Config for what lasts.** One optional table, `[fallback]`, maps a full ref to a list of full refs:
  ```toml
  [fallback]
  "zai/glm-5.1" = ["openrouter/z-ai/glm-5.1"]
  ```
  Full refs only: the config is read before any model list, so nothing fuzzy can resolve there. `fallback`, like `search`, can no longer name a provider. Words for a ref replace the config's list for it.
- **One router per chain.** `ModelHub` builds the router of a ref with every target in its chain (`Router::create` gets them all). A fallback in another profile is refused when it is set, with the reason: a work key never spends a personal account. Under `--max-cost` a fallback without a known price is left out of the chain, logged, because the cap could not count its replies.
- **Reasoning per target.** Each target of a chain is asked for reasoning only when the model list says it can reason, so a fallback that cannot is never sent a parameter it would refuse with a 400 (which no fallback cures).
- **A host that never answered is a target that failed.** When a fallback's (or the first ref's) provider cannot even be probed, the chain goes on without it for this call and asks again next call; the switch is reported like any other.
- **Every switch is told.** The hub, which already tells the screen when a provider is down, shows one line per switch: `▶ failover: zai/glm-5.1 → openrouter/z-ai/glm-5.1 (503)` (on stderr under `-p`, a notice in `--json`). `Ledger::on_failover` counts the run's switches, and the run's `models:` line ends with them (`· 1 failover`).

**Consequences.**
- No new flag and no new command; one config table and one word (`then`).
- A role's list in words (2026-12-21, [04](../idea/04-commands.md) § Dynamic) reuses the same word and the same conditions (`provider::can_fail_over`): after a ref's chain, a call goes to the next model of the role's list; commas there mix models across parallel agents.
- Retry still happens only before the first byte; after that the reply is lost on any target, as before.
- Thinking parts still replay only to the provider that wrote them, so a switch drops them (encoders already key on `Message::provider`).
- Not built here: fuel pools and provider credit, and an automatic "same model on another provider" without the user naming it. Both build on this list.

2026-12-18

**Amended 2026-12-23 (v1.3): fallbacks are looked up late.** "One router per chain" above still holds, but the router is made with the first ref alone and looks each fallback up when a call has nobody else to ask, in order, one at a time. Before, a fallback that hung held up the first request of a run that never needed it. What this record promises holds at that moment instead of at the start: another profile is refused as the fallback is set (that needs no list); under `--max-cost` a fallback whose price is still unknown when its turn comes is passed over and logged; no reasoning is asked of a target not known to reason. "Every switch is told" now covers a model that is not even asked, because an earlier call found it out of quota: one line a run, `▶ failover: zai/glm-5.1 → openrouter/z-ai/glm-5.1 (out of quota until 14:05)`.

**Amended 2026-12-27: refused content is restated, then has a stand-in nobody named.** Providers' filters decline ordinary work now and then, and a run whose main model had no fallback ended there, waiting for a `/model`. For that one reason, and no outage or empty balance, auto staff lends main another family's model of the same profile ([15 § 2](../idea/15-contracts.md)). First that model restates the newest message plainly and neutrally, keeping the exact task and technical detail, and main is asked once more with that wording (`x: refused the content — …: y reworded it, x goes on`). If the filter still declines, the helper answers in main's place while the conversation holds what was refused; the model it stands in for can be asked for ideas as `advisor`. Any provider's refusal counts, whatever words it comes in, and no vendor is named in the code. Restating is bounded: one helper at a time from the same profile's picks, no tools or cache marks on the one-shot restatement, once per refused message and at most three times in a run. Words still win: named fallbacks are asked first, and "just X" or `LOL_AUTO_STAFF=0` means no other model is picked at all.
