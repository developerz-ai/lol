# 025 — `/effort`: how much the model thinks

**Context.** lol picks the thinking by the model's tier and the agent's role ([02](../idea/02-providers-and-profiles.md) § Reasoning). A person at the prompt knows more about the task in front of them: a hard diagnosis is worth more of it, a round of routine edits less. Saying so in words does not change what lol asks the provider for.

**Decision.** A sixth command beside those of [003](003-five-commands.md). `/effort off | low | medium | high | xhigh | max` sets it for main and the workers, `auto` gives it back to lol, and alone it opens a slider that says which level is the default. It needs no turn to end: a run in flight has it from its next request on. It holds until lol exits, over `/clear` and `/resume` too, and shows beside the model while it is set.
- What main chose for one subagent (`task {thinking}`) still wins: it knows that slice.
- Judge, plan and review never think less than their own default: a verdict made cheap costs a round of the whole run.
- The slider has the levels that the model really has, as its provider or the public catalog says; `low`, `medium`, `high` where nobody does. `xhigh` and `max` are only ever the user's: lol picks neither, and judge, plan and review get `high` at most from them, as each is a bill of its own. (2026-12-25; before, `high` was the most there was.)

**Consequences.** No flag, and nothing saved: `/model` picks a model for good, `/effort` a pace for now. Vendors know fewer or other levels, so a level is a request, not a limit on tokens or cost; one above `high` that the model does not take is sent as the most it does, and lol says so. A provider that caches by the thinking setting reads the conversation once more after a change.

2026-12-24
