# Models and cost

## Pick a model
```
❯ /model glm
model: glm → work/glm-5.4 · saved as the default
staff: every role on glm-5.4
```
Part of a name is enough. `/model` alone opens a list, and `lol models` prints it. The choice stays until you change it. `lol -m "glm 5.4"` uses another model for one run only.

Every part of lol runs on that model: the agent, its helpers and the judge.

You can also say it in the task:

| You write | Effect |
|---|---|
| "… using glm 5.4" | the workers use it, the main agent stays |
| "… from now on use haiku for explore" | until you leave lol |

It holds for this task, unless you say "from now on". The main agent can't change in the middle of a task: use `/model` before you start. More wordings: [the commands](../idea/04-commands.md#dynamic-say-it-in-words-per-command).

## See what was spent
The status line under the prompt is always there. While a task runs it shows that task's time, ETA, tokens and cost; between tasks it shows the model and what the session spent so far:
```
 claude-opus-5-5 · 90.7k tok · $0.15
```
Each agent row names the model that agent runs on. `/usage` shows the session and today:
```
❯ /usage
   agent  model                    in    out cached    cost   time
 ● main   work/claude-opus-5-5  12.3k   1.5k  75.6k   $0.14     0s
 session  90.7k tok · $0.15  (judge, compaction and pulses included)
 today    90.7k tok · $0.15  work/claude-opus-5-5
```
A cost is calculated from the provider's price list, or from [models.dev](https://models.dev) when the provider has none. Your invoice decides. If a price is unknown, the cost stays empty; it is never shown as $0. On a flat-rate plan, go by the tokens.

## Set a limit
There is none unless you set one. A big task can cost a lot.
```bash
lol --max-cost 5        # stop at about 5 USD
lol --max-turns 40      # stop after 40 replies of the main agent
```
- The limit is checked after each reply, so the last one can go a little over.
- `--max-cost` covers everything this lol does until you leave it, over `/clear` and `/resume` too.
- It needs a known price, and says so if there is none:
```
lol: --max-cost needs a priced model, and the price of work/claude-opus-5-5 is unknown, so the cap could not be enforced
fix: pick a model with a known price (lol models), or cap with --max-turns
```
- It can't count a reply for which the provider reports no token usage.

## Long conversations
When a conversation gets too long for the model, lol replaces the older part with a summary and goes on. `/compact` does it now. `/autocompact 60%` does it earlier, for every session from now on; `/autocompact auto` goes back to the default.
