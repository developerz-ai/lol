# Models and cost

## Which model
You need not choose: without a choice lol starts on the newest model of the strongest coding family your provider lists (Claude Opus, then GPT, Sonnet, GLM, Kimi, DeepSeek, Qwen), and names it in the first line. Change it when you have a reason:

| You want | Do |
|---|---|
| the best result | the strongest model your key reaches. It decides, cuts the work and reads every report |
| a smaller bill | a cheaper main model. For big tasks lol still lets a strong one plan and check, within [limits](../idea/04-commands.md#auto-staff-a-smart-plan-cheap-code-a-strong-check) |
| a flat bill | a coding plan (z.ai) or a [router](providers.md#pool-your-subscriptions-and-keys) over your subscriptions |
| the conversation to stay on your machine | a local server, with a model that can call tools and a context window of 128k or more |

```
❯ /model glm
model: glm → work/glm-5.4 · saved as the default
staff: every role on glm-5.4
```
Part of a name is enough. `/model` alone opens a list of whose accounts you can use, in every profile: subscriptions first, then what is billed by the token, then free, each with what is left of it.
```
 /model  ❯                                             Enter: its models · type: search all 196
   subscriptions
 ▸ ✓ ChatGPT      work       2 of 2 ready · week 53% used, resets Sun 00:01
     z.ai         work       ready
     Claude       personal   5 of 7 ready · 2 need login · week 58% used
     Claude       work       needs login
   API
     OpenRouter   work       $185 of $200 left, resets 1 Jan
```
An OpenRouter key of your own also says which host is asked for: `cheapest host first` ([how to change it](providers.md#openrouter)).

Enter opens the models of one, Esc comes back. What serves nothing now stays in the list, dim, and says why. A router that lol cannot reach, or whose key is missing, stands at the end under `not connected`; Enter there shows the fix. Behind each model stands what it holds and costs:
```
 /model · work · ChatGPT  ❯                           intel: Epoch AI, CC BY 4.0
                model                      context   $ in / out per M      intel
   subscription · ChatGPT · 2 of 2 ready · week 53% used, resets Sun 00:01
 ▸ ✓ gpt        gpt-6.2-sol                   400k   sub ($1.25 / $10)       168
```
`sub` means that your plan pays; the price beside it is what the API would ask. `intel` is a public capability score, higher is better. Type to search the models of all profiles, words in any order: `glm`, `opus 5.5`, `free qwen`, `personal opus`, `sub`, `cheap`. A source with hundreds of models, like OpenRouter, shows the best of each family until you type. A budget in dollars comes from a multi-ai-router that tells it; an older one shows the share that is used.

`lol models` prints the plain list, on a terminal with the price of each model; into a pipe it writes the names alone. The choice stays until you change it. `lol -m "glm 5.4"` uses another model for one run only.

## How much it thinks
lol picks that by model and role. For a hard bug you can ask for more, for routine edits for less, also while it works. `/effort` opens a slider; ←/→ moves it, Enter takes it:
```
 Effort · gpt-6.2-sol
   Faster                                       Smarter
   ─▲──────────────────────────────────────────────────
   auto    off    low    medium    high    xhigh    max
   the default: low on gpt-6.2-sol, more for judges
```
`/effort high` does the same in one line. It holds until you leave lol; `auto` leaves it to lol again. More thinking costs more tokens and time. The slider shows the levels your model has: Claude and GPT go up to `max`, others stop earlier. `xhigh` and `max` are slow and expensive, so lol never picks them itself. A reply at these two may be up to 128k tokens long, four times the usual, unless you set `--max-cost`.

## What a task costs
What your provider charges for the tokens. Five small tasks on real Python projects, one run each, all on GLM 5.1 (2026-12-16, an early lol):

| Task | Minutes | Cost |
|---|---|---|
| add missing tests | 3.9 | $0.08 |
| fix a bug | 4.8 | $0.28 |
| "add a proper CLI for this lib" | 10.8 | $0.60 |
| add a function | 10.7 | $0.65 |
| "drop python 2 support" | 11.7 | $0.73 |

All five passed their hidden checks without a message from a person ([the record](../../evals/results/2026-12-16-lol-live-glm-5.1.md)). A stronger model costs more per token, and a big goal takes many times more of them. So for the first big one, [set a limit](#set-a-limit).

## Who runs on what
The model you pick runs the main agent, always: it talks to you, decides and hands out the work. For the other roles lol picks from the same profile by itself (auto staff, on by default):

| Role | Runs on |
|---|---|
| main | your model |
| plan | the strongest model of the profile that costs at most 50 times yours |
| workers, explore, summaries | the cheapest one that is good enough, never dearer than yours |
| judge, review | a strong one of another family than the one that did the work |
| advisor | the planner's model; called rarely, for a hard question or a second opinion: it gets a brief and gives advice, with no tools |

Small tasks stay on your model. With one model in the profile, or a list without prices, every role runs on yours, and `/model` says so (`staff: every role on glm-5.4`, above). To keep every role on your model for good, start lol with `LOL_AUTO_STAFF=0`. Each agent row names its model, and a run that used several ends with a `models:` line and what each cost. How it picks, and what it never picks: [auto staff](../idea/04-commands.md#auto-staff-a-smart-plan-cheap-code-a-strong-check).

## Say it in the task
| You write | Effect |
|---|---|
| "… using glm 5.4" | the workers use it, the main agent stays |
| "… use subagents with glm" | the workers use the newest GLM your provider lists. A version only when you say one: a number the main agent makes up is corrected, and it has to insist to get it (`glm-4.6 is no version the user named: glm → work/glm-5.4 (name it again to keep it)`) |
| "… workers on deepseek and gpt" | the workers take turns between the two, and each stands in when the other fails |
| "… workers deepseek 4 then hy4 flash then sonnet" | every worker on deepseek 4; the others only stand in when it fails, in order |
| "… workers ds 4, hy4 flash then sonnet" | workers take turns between ds 4 and hy4 flash, sonnet stands in after both |
| "… opus, gpt 6.2 plans" | any role takes a list the same way (plan, explore, judge, compact); the judge starts with the first of another family than the work |
| "… with just opus" | every role on opus, for this task |
| "from now on just glm 5.4" | every role on it, also in later sessions, until you pick with `/model` |
| "… from now on use haiku for explore" | until you leave lol |
| "with 4 agents" | how many helpers ([Big tasks](big-tasks.md#while-it-works)) |

It holds for this task, unless you say "from now on". The main agent can't change in the middle of a task: use `/model` before you start. It is one model, never a mix: "kimi then glm orchestrates" gives it a fallback instead. `/model` shows a role with a list as its first model and how many more (`worker ds-4 +2`). More wordings: [the commands](../idea/04-commands.md#dynamic-say-it-in-words-per-command).

Name none, and the main agent decides job by job. It knows your profile's models as a short list, cheapest first, each with its capability and its price against your own model: mechanical work goes to the cheapest that will do, a hard job a step up. A model that costs more than ten times yours does a job only when you name it ("claude for the parser"), when a plan marks the job as hard, or when a slice has failed its check twice; one line then says what it costs: `worker:src/net runs on claude-fable-5.2: 40x main's price`. "Use a subagent per problem and decide yourself which model each one runs on" has it do so for every one of them.

## A model that stands in when one goes down
A model can have fallbacks, tried in order when it fails ([decision 016](../decisions/016-provider-failover-words.md)). Say it in words; the first model is the one used, the rest stand in:
```
/model glm 5.1, then openrouter/z-ai/glm-5.1
```
The comma is optional and each part is any name `/model` takes, `glm fastest` too; a command file's `model:` line takes the same words. To keep fallbacks, add a table to `~/.lol/config.toml`, with full names:
```toml
[fallback]
"zai/glm-5.1" = ["openrouter/z-ai/glm-5.1"]
```
A provider whose key is only in your environment may go without its `env.`: `zai/…` is `env.zai/…` there. A fallback in another profile is refused, so a work key never pays for a personal account. lol says at the start which row it left out, and why. Each switch is shown as one line, `▶ failover: zai/glm-5.1 → openrouter/z-ai/glm-5.1 (503)`, and the run's `models:` line ends with how many there were (`· 1 failover`). One that [refuses the content](trouble.md#during-a-run) of a request is passed over too, `(content refused)`, as long as the conversation holds what it refused. A model lol picked for a role that goes down is not waited for: your model takes that call over. A model known to be out of quota is passed over without being asked, told once a run.

## See what was spent
The status line under the prompt is always there. While a task runs it shows that task's time, ETA, tokens and cost; between tasks it shows the model and what the session spent so far:
```
 claude-opus-5-5 · 104k tok · $0.12
```
Each agent row names the model that agent runs on. `/usage` shows the session and today:
```
❯ /usage
   agent  model                    in    out cached    cost   time
 ● main   work/claude-opus-5-5   9.1k    530  90.9k   $0.10    26s
 session  104k tok · $0.12  (judge, compaction and pulses included)
 today    104k tok · $0.12  work/claude-opus-5-5
 account  work · pool 4/5 ready, 1 needs login
```
In a session you took up again, a row `of that` says how much of it was used since.

The last line is what is left on the account, for the two that say it: a [router's pool](providers.md#pool-your-subscriptions-and-keys), and the credit limit of an OpenRouter key (`openrouter · $41.70 of $50 left`). lol reads it again every 5 minutes while it works.

A cost is what the provider says it charged, when it says so (OpenRouter does); else it is calculated from its price list, or from [models.dev](https://models.dev) when it has none. Your invoice decides. A model without a price leaves the cost empty; it is never shown as $0. `~$1.23` means that a part is lol's own estimate: a reply that was cut off, that you stopped, that came without token usage, or that used a cache whose price is not listed. OpenRouter lists one price for a model and its hosts ask others, so such a part can be off, most of all with `fastest`. Where a list has dearer hours, the hour counts in which the reply ended. models.dev has no hours, and DeepSeek charges twice its listed price from 01:00 to 04:00 and from 06:00 to 10:00 UTC on weekdays: with a key of DeepSeek's own, what lol shows and what `--max-cost` counts is half of the bill then. On a flat-rate plan, go by the tokens.

## Set a limit
There is none unless you set one. A big task can cost a lot.
```bash
lol --max-cost 5        # stop at about 5 USD
lol --max-turns 40      # stop after 40 replies of the main agent
```
- The limit is checked after each reply, so the last one can go a little over.
- `--max-cost` covers everything this lol does until you leave it, over `/clear` and `/resume` too. What a run cost in an earlier lol is not in it: `lol -c --max-cost 5` says how much that was, and may spend 5 USD more.
- It needs a known price, and says so if there is none:
```
lol: --max-cost needs a priced model, and the price of work/claude-opus-5-5 is unknown, so the cap could not be enforced
fix: pick a model with a known price (lol models), or cap with --max-turns
```
- A reply without token usage, or one that was cut off, counts by an estimate on the high side.

## Long conversations
When a conversation gets too long for the model, lol replaces the older part with a summary and goes on. It also does so just before a price step: from 100k tokens on, Claude Haiku 5.5 costs five times as much for the whole request, and GPT from 272k twice as much. By default that is at 200k tokens, or when a smaller window is full: every step sends the whole conversation again, so a long one is what a long run pays for. `/compact` does it now. `/autocompact` opens a slider for it, from 50 % to never, that says at how many tokens each step is; what you take holds for every session from now on, and `auto` is the default again.

Vendors keep a conversation for a while and charge little for what they still have: a tenth of the input price with most, a twentieth with the newest Claude, GPT and Gemini models. So lol sends each request with the same beginning as the last one, also for your next line and after `lol -c` within the hour. A break of more than an hour, `/model` and `/compact` start it anew, and the next request pays the full price once.

Anthropic forgets a conversation after five minutes. While lol waits for its helpers, CI or a long command, it asks Anthropic's API every 4 minutes to keep it, for an hour at most: that costs a twentieth of the input price each time with the newest Claude models (a tenth with older ones), where writing it all again costs one and a quarter to two times that price. These requests are in `/usage` and count for `--max-cost`. lol never does it while it waits for you, nor through a gateway or OpenRouter.
