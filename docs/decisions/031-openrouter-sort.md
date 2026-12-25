# 031 — OpenRouter: the cheapest host by default, the fastest on request

**Context.** OpenRouter has several hosts for an open-weight model and picks one for each request, by price, speed and reliability together. Their prices are far apart (deepseek-v4.1-flash: $0.03 to $0.58 per million input tokens, 2026-12-25), and the same work cost up to three times as much from one run to the next ([00 § Limits](../idea/00-thesis.md#limits)).

**Decision.** lol says what to prefer, with OpenRouter's `provider.sort`. A provider at `openrouter.ai` gets `price` unless its table in `config.toml` has another `sort`: `"throughput"` (the fastest), `"latency"` (the first word soonest) or `"balanced"` (nothing is sent: OpenRouter's own mix). For one model, in words: `/model glm, cheapest`, `/model glm, fastest`, and so wherever a model is named. The word becomes OpenRouter's own ending of the id, `:floor` or `:nitro`, so it is saved and shown with the model, and an id typed with an ending is the same thing. Such an id is sent without `sort`.

**Why.** Value per dollar is the measure ([00](../idea/00-thesis.md) § Principles). `price` also turns off the step that orders the hosts anew at every request with tools (Auto Exacto), which OpenRouter advises for agent loops that live off their cache. A word said of a model that OpenRouter does not serve is an error: it must not move work from a plan that is paid for to one billed by the token.

**What a sort is not.** It is a preference, not a list tried from the top: OpenRouter still picks at random among the best few, and leaves out a host that fails often. What keeps a session on the host that has its cache is the session id lol sends ([15 § 2](../idea/15-contracts.md)), under any sort. `:floor` and `:nitro` are a little more than the sort: they also let in a vendor's flex or priority tier, at that tier's price.

**Measured** on deepseek-v4.1-flash, 2026-12-25: 18 requests in 3 sessions each, every session on one host from start to end. `price` $0.0015, `balanced` $0.0013, `throughput` $0.0046. So the fastest costs about three times as much, and in this small sample `price` saved nothing over OpenRouter's own mix.

**Consequences.**
- The cheapest host can be slow, or serve the model at a smaller quantization (fp4). lol does not filter by that; `fastest` is one word away.
- `require_parameters` stays, so a host without tool calls is never picked for its price.
- OpenRouter lists one host's price for a model, not that of the host that answers. The bill (`usage.cost`) counts, for `--max-cost` too. Only a reply that was stopped or cut off is estimated at the list price, which can be too low for `fastest`.
- A router in between (multi-ai-router) has its own order, and lol sends it no `sort`. The words work for the models of its OpenRouter account, as it passes the endings on.

2026-12-25
