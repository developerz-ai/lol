# 02 — Providers and models

**Tell lol where your tokens come from. Everything else is automatic or said in words.**

## Config: optional
No file at all works: a key in the env (`ANTHROPIC_API_KEY`, or `ANTHROPIC_BASE_URL` + `ANTHROPIC_AUTH_TOKEN`; `OPENAI_API_KEY` [+ `OPENAI_BASE_URL`]; `OPENROUTER_API_KEY`; `ZAI_API_KEY`) becomes a provider. `ANTHROPIC_AUTH_TOKEN` (also as a config `key = "$ANTHROPIC_AUTH_TOKEN"`) is sent as `Authorization: Bearer`, as the gateways that hand out such tokens expect; every other Anthropic key as `x-api-key`.

More than one source → run `lol init` (interactive: presets, live key check, default model; [01](01-cli.md) § Install), or `lol connect <url> [profile]` for a router, which signs in where it offers that (§ Signing in to a router). Both write `~/.lol/config.toml`. Hand-editing works too. It holds providers and, if you want them, `[fallback]` and `[search]` (below), nothing else:
```toml
[mar]                                     # name it anything
url = "https://router.example.com"
key = "mar_live_…"                        # or "$MAR_KEY" (env var) or "!pass show mar" (command)

[openrouter]
url = "https://openrouter.ai/api/v1"
key = "$OPENROUTER_API_KEY"

[personal.zai]                            # a dotted name groups providers: profile "personal"
url = "https://api.z.ai/api/coding/paas/v4"
key = "…"
```
That is all of a provider: `url` + `key`, and at `openrouter.ai` a `sort` if you want one (§ OpenRouter's hosts). A provider with no `key` line is keyless (a local server, a free gateway that refuses any credential): lol sends it no auth header. A key from the env only is named `env.<provider>` (`env.openrouter`); `openrouter/<id>` reaches it in `-m` and `/model` when no provider of that name is configured and no provider lists that exact id; `[fallback]` takes full refs only (`env.openrouter/<id>`). Optional profile = the part before the dot. `lol init` writes through a symlinked `config.toml` (into the directory realpath(3) gives for the link's target; one that does not resolve, a missing or dangling directory, refuses the save) and keeps the previous file as `config.toml.bak`. Written 0600; keys of 8 characters or more scrubbed from every log, `lol.db`, display and `--json`.

What that covers: a configured key in what models, tools and messages produce. A key the user put in a directory name, or typed as a model ref, is not treated as a secret on this machine: it is already in plain form on their disk or in their shell history, and lol needs the real path and the real ref to resume a session, so `lol.db`, the terminal title and the status line may show it. The system prompt names the directory, its files and the branch and goes to every provider in use, so it is scrubbed. Tool output goes to the model as it is: a command that prints a key, or a path that holds one, shows it to the model's provider.

### Signing in to a router
`lol connect <url> [profile]` and `lol init <url>` speak the OAuth 2.0 device grant (RFC 8628, decisions [026](../decisions/026-init-url.md) and [028](../decisions/028-connect-and-mix.md)), so any server that has it can hand lol a key; multi-ai-router does. The key is an ordinary one: written to `config.toml`, scrubbed, revoked in the router's console.

| Step | Request | What lol holds the answer to |
|---|---|---|
| Is there a sign-in | `GET <origin>/.well-known/oauth-authorization-server` (RFC 8414) | a device endpoint, a token endpoint and the device grant, both at the typed origin; at another one it is refused, and the message names it. No such document → the key prompt. 502, 503, 504 or no connection → the error, not the prompt |
| Start | `POST` to the device endpoint: `client_id=lol`, `client_name=lol <version>`, `device_name=user@host`, `profile=<profile>` for the key's name there | the link: https (or http on this machine), one line of plain ASCII, at most 512 bytes, no `user@`. The code: at most 32 such characters. `expires_in` above 0, taken as 30 min at most. `interval`: 5 s when it is missing or below 1, 60 s at most |
| Ask until it is approved | `POST` to the token endpoint, each `interval` | `slow_down` or a 429 adds 5 s. A 5xx or a lost connection is asked again until the code expires. The key: 8 to 4096 characters of a bearer token (RFC 6750), so never a `$VAR` or a `!command`. `expires_in` above 0 → lol says until when the key works; without it no date is shown |

Forms go out, JSON comes back, and no redirect is followed. An answer counts up to 64 KiB, and must be whole within 30 s: a larger one is a web page, so there is no sign-in; a slower one is a lost connection.

Optional, only if wanted: `[search] url = "…"` (a SearXNG) or `[search] brave = "$BRAVE_KEY"` ([15 § 3a](15-contracts.md)), and `[fallback]`: full refs mapped to the refs that stand in when one fails (§ Mixing, [decision 016](../decisions/016-provider-failover-words.md)). `search` and `fallback` are no names for a provider (a `[fallback]` table with a `url`, from before there were fallbacks, still is one). Nothing else is configurable: no aliases, teams, model tables, guards, queue sizes or UI options.

### OpenRouter's hosts
An open-weight model has many hosts there, at prices and speeds far apart. lol asks for the cheapest ([decision 031](../decisions/031-openrouter-sort.md)); `sort` in the provider's table asks for another:

| `sort` | OpenRouter prefers |
|---|---|
| `"price"`, or no line | the cheapest host |
| `"throughput"` | the fastest |
| `"latency"` | the one whose first word comes soonest |
| `"balanced"` | nothing is sent: OpenRouter weighs price, speed and reliability itself |

Another word is a config error that names these. So is `sort` in the table of any other server: only OpenRouter has hosts to choose from. `lol init` and `lol connect` keep the line. The heading of OpenRouter's models in `/model` says it: `$41.70 of $50 left · cheapest host first`.

For one model, in words: `glm, cheapest` or `glm fastest`, wherever a model is named (§ Naming a model). It becomes OpenRouter's ending of the id, `:floor` or `:nitro`. An id with such an ending goes out as it is, without a `sort`, and has the price, window and fallbacks of the model without it, which is the one the list has. `:free` is a model of its own.

## Everything else, automatic
| Thing | How lol knows |
|---|---|
| API format (Anthropic Messages / OpenAI Chat / OpenAI Responses) | probed once per provider (the shape of `/v1/models`; a 1-token request where an OpenAI-shaped list has a Claude model), cached in `lol.db`; a router that speaks both → what its model list says of the model: `preferred_dialect` where it has one (multi-ai-router), else Anthropic for a model of an OpenAI account (`owned_by`), as GPT's sealed reasoning comes back through that format alone; else Anthropic for Claude-family models, OpenAI for the rest. A list with `billing_class` is multi-ai-router's, which speaks Anthropic: no test request. Responses is used on `api.openai.com` only: no other host serves it reliably |
| Quirks (how a server spells thinking, wants reasoning back, caches) | from the host, and behind a gateway or router from the vendor that serves the model, named in its id: GLM, DeepSeek, Kimi, MiniMax, MiMo, Qwen, Claude ([15 § 2](15-contracts.md)); an id that names none ("fast") stands for what the router's list says it is (`resolved_model`, `owned_by`), else for the model the first reply names (`x-router-served-model`), remembered; learned and cached per host and model for a week on the first 400 that names a parameter lol sent |
| **Models** | `GET /v1/models` per provider, kept in `lol.db` and refreshed every 6 h (§ Fresh without waiting). **Names are never hard-coded**: whatever a provider lists today is usable the day it ships: a model the cached list lacks, or a changed URL or key, refetches at once. A name a fresh list lacked is not asked for again for a minute |
| Context size, max output, pricing, tool support, reasoning | 1) the provider's own model list (`context_length`, `max_completion_tokens`, OpenRouter `pricing`, `supported_parameters`); 2) else the public [models.dev](https://models.dev) catalog, matched by model id, refreshed every 6 h too; a model still without a price has both asked again, at most hourly: the list only if its provider prices models or models.dev does not know the provider, answered or not; models.dev until it answers; 3) else learned: a context-overflow error records the real limit for that model. A price only from models.dev's entry for the seller behind the URL: a router lol knows no prices of may charge more than the vendor, or nothing, and a cap must not count on a guess. What OpenRouter says it charged for a reply (`usage.cost`) beats every list, shown and capped. Unknown cost → blank, never `$0`. A long prompt's higher price (Claude Haiku 5.5 from 100k tokens, GPT from 272k) counts for the whole request, as it is billed |
| Whose accounts serve a model behind a gateway, and how they bill | the gateway's list (multi-ai-router's, told by `billing_class`): `owned_by` names the source (`openai-oauth`, `zai`, `openrouter`), `billing_class` how it bills now (`subscription`, `metered`, `free`), `billing_classes` every way it may, so a model that can cost money once its subscription is spent is known as such. `/model` groups by both. In any other list `owned_by` ("system", "openai") is anybody's word and says no source. A model that only the router's catalog names (`GET /v1/catalog`: what its OpenRouter account passes on) is listed too, under the first of its `providers`. A provider that is no gateway is `metered` at the address of a known seller, a subscription at that of a coding plan (z.ai's), and else nobody can say |
| Reasoning | asked of every model the catalog says can reason, by the tier of the model asked for and the agent's role. A model is **cheap** when the catalog prices its input under `kCheapInputUsdPerMtok` (1.00 USD per million tokens, `Pricing::in`), else **smart**, an unknown price included. Smart: low, medium for `judge`, `plan` and `review`; cheap: medium, high for those three (a cheap model needs the thinking to be good; value per dollar, [00](00-thesis.md) § Principles 1). `/effort` sets it for main and the workers until lol exits ([04](04-commands.md)), up to `xhigh` and `max`, which lol never picks: the levels a model has come from its provider's list, else from models.dev; one above `high` that it is not known to take is sent as the most it takes, and a 400 that refuses one teaches lol the same; at these two a reply may be longer than 32k tokens ([15 § 11](15-contracts.md)); main may set it per subagent with `task {thinking}`, which always wins ([05](05-subagents.md)). It is always said, also where a vendor has fewer words (GLM, DeepSeek, Kimi: low, high): left out, they think at their dearest level. Off is said too (a pulse, the second try of a judge or a summary that thought its reply full), to a model its list says can think: `none` on OpenRouter and OpenAI, the switch of z.ai, DeepSeek and DashScope, and `low`, the least there is, where a model always thinks: its server says so with a 400, once, or its docs name no word for off. Whether that pays is not measured yet ([00](00-thesis.md) § Limits). A thinking part replays only to the provider that wrote it |
| Default model | your last `/model` or `lol use` pick, in `lol.db`; first run → the strongest coding model of the first provider that lists any, by the family and the version in its id |
| Subagent models | auto staff from the same profile, unless your words name one (`LOL_AUTO_STAFF=0`: main): capability from Epoch's open index, price from the lists ([04](04-commands.md) § Auto staff) |
| Capability | the Epoch Capabilities Index (Epoch AI, CC BY 4.0), fetched without a key and only when auto staff or the `/model` list needs it, every 6 h; a model it does not name exactly has no score. If it goes away or changes its format, prices stand for strength (the plan role takes the dearest fit model, workers a cheap fit one, under $1/M input and cheaper than main) and the log says so; every role stays on main only when main has no price or no other model is fit ([decision 012](../decisions/012-auto-staff-on-an-open-index.md)) |

### Fresh without waiting
Model lists, prices and what models.dev says share one age limit, 6 h (`provider::Catalog::kTtl`).
- **Older data still answers, at once.** lol uses what it has and asks again in the background; one lol process asks, the others read its answer from `lol.db`. Only a first use, with nothing cached, waits for the network (5 s at most before a turn, 2 min where `--max-cost` needs the price and no fallback can answer; auto staff's picks 1 s, and picks that come later join the run at main's next step, [04](04-commands.md) § Auto staff). Auto staff asks every provider of the profile at once; one that hangs on its first list is passed over after 5 s, like one that answers with an error, and the others still count.
- **Where several providers are asked** (`/model`, a model named in words), one that hangs holds up the others for 5 s, once; its list comes in the background and is there the next time. A list that could not be read when a run began is looked at again every 5 minutes, in the background too, so a run of days does not stay without prices and windows.
- **The first request waits only for what it needs**: the list of the model it goes to. A fallback is looked up when a call needs it (§ Mixing), a gateway's pool in the background (§ Fuel). Spawn to first token of `lol -p` against local fakes, 2026-12-23 (debug build, a busy machine; medians of 7 starts, the last row 1 start before and 5 now; the first row's difference is noise):

  | What answers late | Before v1.3 | Now |
  |---|---|---|
  | nothing | 131 ms | 114 ms |
  | a gateway's pool status, after 300 ms | 441 ms | 132 ms |
  | a gateway's pool status, never | 2.1 s (gave up after 2 s) | 110 ms |
  | a fallback's host, which accepts and never answers | 125 s | 147 ms |
- **No network** → the old list stays in use, however old. `lol models` prints each list's age on stderr (`openrouter: 473 models, updated 3 h ago`).
- models.dev is 7 MB: it is asked with its ETag, so an unchanged copy costs one 304, and `lol.db` keeps only the entries lol can use.
- **A run keeps the prices it started with**, so the cost on screen does not jump when a list is refreshed midway. `--max-cost` counts the dearer of the starting and the latest known price ([15 § 7](15-contracts.md)).
- An exit never waits for a refresh: it is cancelled, and the next lol asks again.

## Naming a model: fuzzy and dynamic
Anywhere a model is named (`/model …`, `lol -m …`, plain words) lol matches against the live catalogs:
- `opus` → the newest `*opus*` a provider in the current profile serves. Another profile answers only when this one has no match at all, however loose.
- `glm 5.4` → `glm-5.4`; "glm 5.4 from z.ai" narrows to provider `zai` (or a router's `zai/…` ids, or its z.ai account). `from`, `on` and `via` say the same.
- "gpt from work", `work/gpt` → the newest GPT of the profile `work`; "chatgpt from work" → what its ChatGPT accounts serve, "work openrouter hy4 flash" → that model of its OpenRouter account. Whoever names a profile means no other account: what `work` does not have is not taken from elsewhere, though the profile in use has it.
- In words to a run ("plan with my claude") a name that fits the model you picked is that model, not a newer one of its family. `/model opus` is the newest.
- What is paid for comes first: "gpt" is a model of the ChatGPT accounts while they serve one, not a newer one billed by the token. Words that name the account (`gpt from openrouter`), or that fit nothing else, say otherwise.
- `model:` in a command or role file is nobody's word about accounts: where only another profile has the model, the one that would run without the line does, and one line says so, unless the file names the profile (`opus from work`).
- Nothing fits ("hy4 flash or something like that") → the answer names up to five near ones of the place that was named, nearest first, and main takes one. A provider that gave no list says why, with its `fix:`.
- "kimi k3 from the router's openrouter" → `moonshotai/kimi-k3` on `mar`.
- `glm from openrouter, fastest` → `openrouter/z-ai/glm-5.4:nitro`; `cheapest` → `:floor`. With `then`, each name has its own: `glm fastest, then kimi`. Only for a model that OpenRouter serves, itself or as an account of a router: said of another one it is an error that names the model, never a move to OpenRouter. In a role's list the comma before the word starts no new model.
- `ds 1214` → `deepseek/deepseek-v4.1-flash-1214`: `ds` is what people write for DeepSeek, and the `v` of a version may be left out (`deepseek 4.1`). A variant with an ending (`:batch`, `:tee`) is taken only when its word is said.
- The exact name wins over a longer one, also when the vendor is spelled another way: `zai/glm-4.6` → `z-ai/glm-4.6`, never `z-ai/glm-4.6v`. Numbers count in their order: `opus 5.5` is never `claude-opus-5.6`; a date stands for itself (`deepseek v4 0731` → `deepseek-v4-flash-0731`).
- A full ref is exact: `mar/claude-opus-5-5`, `personal.zai/glm-5.4`. The two-part `provider/model` is canonical; `profile/provider/model` is accepted as an alias (`personal/zai/glm-5.4` = `personal.zai/glm-5.4`, `default/` the unnamed profile).
Ties → the default profile, then the newest version. The resolution is shown in one line (`opus → mar/claude-opus-5-5`).

## Profiles: one in use
The part before the dot groups providers (`[work.router]`, `[personal.router]`); the unnamed one is called `default`, the environment's keys `env`. A run stays in the profile of its main model, but for a model you name in another one (§ Mixing). There is one default model for every repo, and its profile is the one in use:
- **`lol use work`** makes a model of `work` the default, until the next `lol use` or `/model`, and says so in one line: `using work: work.router/glm-5.4`. It takes the model `work` had when `lol use` last left it (`last_model:<profile>` in `lol.db`), else the strongest coding model of its list, as a first run does. So it works offline with a last model or a cached list. If neither is there and no provider answers, it exits 2 and changes nothing.
- The start of a name is enough. An unknown name, or a start that fits several, exits 2 and names the profiles.
- **`lol use`** alone lists the profiles with their models and marks the one in use. It asks no provider.
- An open or resumed session keeps its model, and `-m` is for one run, as before. Like a `/model` pick, a switch ends "from now on just X".
- lol does not look at whose repo it is in: a repo of the other org needs its `lol use` first ([decision 024](../decisions/024-lol-use.md)).

## Mixing providers in one run
Any mix, in words ([04](04-commands.md) § Dynamic): "using glm 5.4 from z.ai" sets the workers; the orchestrator stays your `/model`. Over profiles too: with main on `personal`, "workers gpt from work" runs them on the other router ([decision 028](../decisions/028-connect-and-mix.md)). Main's prompt names the providers of the other profiles in one line, and that they are only for a model the user asks for there; without such words everything stays in the profile in use. A 429/5xx before any output → retry, then the ref's fallbacks, in order ([decision 016](../decisions/016-provider-failover-words.md)):
- In words: `/model glm 5.1, then openrouter/z-ai/glm-5.1` (also in `-m` and a command file's `model:`); each part resolves like any name. Words last for this lol process; the saved default is the first ref alone.
- In the config, for what lasts: `[fallback]` with full refs, `"zai/glm-5.1" = ["openrouter/z-ai/glm-5.1"]`. Words for a ref replace its list.
- Per role, in words: any role but main takes a list, "workers ds 4, hy4 flash then sonnet": commas mix (parallel agents rotate), ` then ` stands in. When a ref's chain is spent on these conditions, the call goes to the next model of the role's list ([04](04-commands.md) § Dynamic).
- A fallback's list, price and key are read by the first call that has nobody else to ask, one fallback at a time: one that does not answer holds up nothing another can do. Until then nothing depends on them. A fallback whose list cannot be read is asked all the same: its cost stays blank, and no reasoning is asked of it. What can be refused without a list (another profile, no full ref) is refused as the fallback is set.
- Each switch is one line, `▶ failover: zai/glm-5.1 → openrouter/z-ai/glm-5.1 (503)`, and the run's `models:` line counts them. One that refuses the content of a request hands it to the next, `(content refused)`, and so does each later request that still holds it ([15 § 2](15-contracts.md)). A model known to be out of quota is passed over without being asked; that is told once a run, `(out of quota until 14:05)`, and again when it was back and ran out once more. Under `--max-cost` a fallback without a known price, looked up when it is needed, is passed over and logged, so the cap still counts every reply.
- Planned: the same model on another provider without the user naming it, then the role's auto pick. Never across profiles: a work key never spends a personal account; a fallback in another profile is refused when it is set.

## Fuel: how much is left
lol reads what each source exposes, no config. Built, all three:
| Source | Reading | Shown as |
|---|---|---|
| a gateway's pool (`GET /v1/providers`) | accounts `available`, `needs_reauth`, `cooling[].cooldown_until`. Per source its accounts by state (`active` is ready, `cooling_down`, `exhausted`, `needs_reauth`, `disabled`) and when the first cooling one is back; from a newer router also `billing` (the class most of them have), `windows` (the used share of each quota window and its reset, and from a router that says it, a budget's limit and what is left of it in USD, shown as `$185 of $200 left, resets 1 Jan`) and `usage` (what this key used there since 00:00 UTC). An older router does not say these, and lol then shows none, never a zero | `pool 4/5 ready, 1 needs login` (a cooling account counts as ready here, as the router counts it); source by source in `/model` and `/usage` |
| OpenRouter (`GET /api/v1/key`) | what is left of the key's limit, or of an admin's budget when that one blocks first; a key without either shows nothing | `$41.70 of $50 left` |
| Any provider's rate-limit headers (`anthropic-ratelimit-*`, `x-ratelimit-remaining-*`) | requests/tokens left in the window, reset time | `82% left` |
- **The account is read in the background**, when a list is loaded and after a reply once the last reading is 5 minutes old; no request waits for it. `/model` asks every listed provider that tells it and was not read in the last 5 minutes, all at once, and waits 1.5 s at most. `/usage` asks the provider in use the same way, and says `not known yet` when no answer came in that time; the status line shows it in a big run. A credit at zero stops no run by itself: a 402 or 403 does that, and free models go on without money. A window from a reply's headers never takes its place.
- **Usage-limit notices count as fuel**: an answer like "session limit · resets at 2026-12-14T13:00:00Z" (a 429 or a 402 with a reset a minute to eight days away) is an account condition, not a task failure: no retry burn, no task marked done or failed; the account is treated as exhausted until the stated reset, for that model: behind a gateway other accounts serve the other models.
- **An empty balance is not a rate limit**, whatever the status: Anthropic says it with a 400, z.ai and OpenAI with a 429, OpenRouter's key cap is a 403. The run switches to a fallback or stops and says so; it waits for money only when the answer names the time there is more (a budget at OpenRouter that starts anew).
- **Out of fuel is a pause, not a failure**: every account in the pool exhausted, or a limit hit that names its reset time → the run parks: one line (on stderr in `-p`, a `park` event in `--json`), `⏸ resumes 14:05` in the status line, sleep until the earliest reset without asking anybody, and on by itself. The line names the model, and the accounts where the gateway says them: `⏸ work.router/glm-5.4 is out of fuel until Dec 31 14:13 (4d20h): team plan`; other accounts of the router may be free and not serve it. When what stands in for the model is back first, the line names both. **A subagent waits only for a reset within the hour**: main sits and waits for it meanwhile, so with a later one its call fails at once with the same words, the next model of its role's list goes on, and without one main is told to give the work to another model. An automatic pick does not wait at all: main answers in its place. A ref with fallbacks switches to them first ([§ Mixing](#mixing-providers-in-one-run)); planned: the router's `/events` stream.
- **A `!command` key that ran out** is fetched again: on a 401 lol runs the command once more and goes on with what it prints, when that is another key; no fallback is asked and no switch is told. When it is not, the 401 counts like any other. While a fallback can answer, it does so after 5 s, and the command is not run again for a minute; a key it prints late is used from then on. A first key that has not come yet is waited for the same way; only the start of lol waits for every configured key, side by side, 30 s at most for each.
- **A provider that is down is a pause too**: `⏸ waiting for openrouter since 14:05` (on stderr in `-p`, a `wait` event in `--json`), and the run goes on by itself when it answers. One that breaks on this request alone is told from it by one tiny request, and asked for half an hour at most. Rules: [15 § 2](15-contracts.md).
- Subscription pools are the sweet spot: 40 lols on one pool of subs cost a flat fee; the router rotates accounts, lol shows tokens and the pool's state (planned: `sub ≈ $9 API`, what the same tokens would cost metered).

## Wire layer
- One streaming client, three formats, one internal message model ([15 § 1–2](15-contracts.md)).
- **Prompt caching is the largest lever on cost** (a cached token costs a tenth), so each request of a tool loop repeats the one before it to the byte, and where a vendor caches only what is marked, lol marks the end of the request and the place the last request ended at. A test holds both for 40 steps in every dialect:

  | Vendor | How it caches | What lol does |
  |---|---|---|
  | Claude (Anthropic, a gateway, OpenRouter) | at marks, 4 at most, 20 blocks back | tools, system, the last two user turns; an hour long once an agent waited over 5 minutes between two calls |
  | Qwen (Alibaba, OpenRouter) | at marks; without them, not surely | system and the last two turns |
  | OpenAI before GPT-5.6 | by itself, writing is free; `prompt_cache_key` keeps a conversation on one machine | the key, one per agent; the system prompt first in `input`, as `instructions` are billed uncached |
  | OpenAI from GPT-5.6 on | by itself, writing costs a quarter more; the key says who may read it | one key for the session, and a mark (`prompt_cache_breakpoint`) where the part that agents of one role share ends, so a worker reads the prompt and tools the one before it wrote; a one-shot call (judge, pulse) says `prompt_cache_options: {mode: explicit}`, marks nothing and pays for no writing |
  | z.ai, DeepSeek, Kimi, MiniMax | by itself, when reasoning comes back unchanged | sends each turn's reasoning back |
- **The next line, a resume and a staff change repeat the conversation too** (`tests/e2e/cache_test.cpp`, on the bodies the binary sends). What stood before it in the last request is kept with the session (`Sent`): behind the same prompt and tools, Claude's signed thinking stays. A new environment block (a resume's scratchpad, git, the date, the staff) or an edited instruction file, skill or role does not take the old one's place while the vendor may still have it, an hour; main is told what differs (of an instruction file, its whole new text), and the prompt says them after the next summary. The summary, `/compact` too, is asked with main's own prompt and tools over the history as last sent, before old tool output is cut from it. Agents of one role share prompt, instructions and skills: what is each one's own (role, files, environment) comes in a second block.
- **A price step is a reason to compact.** Where a longer prompt costs at least half as much again for the whole request, from 100k tokens on (Claude Haiku 5.5: five times from 100k; GPT: twice from 272k; from the provider's price list or models.dev), automatic compaction comes 3 % before it. The summary's own request stays below the step too, and what a step may show of tool output is a share of the cheap part, not of the window. The step sizes of a real session of 124 requests, replayed with a model that bills like Haiku: $0.78 without the rule, $0.17 with it (2026-12-23). A run that ends just as it would have reached the step pays under half a cent for nothing; from the first request it would have sent past the step on, the compaction has paid for itself.
- **One connection serves a whole tool loop**: the reply's last event is not the end of its body (OpenRouter sends that a millisecond later), so lol reads on for it, 50 ms at most, and the next step needs no new TCP and TLS handshake. A reply that lol stops itself still closes the connection, so that the server stops too.
- A GPT text goes back with the `phase` it came with (`commentary`, `final_answer`): without it, OpenAI warns, a preamble is taken for the answer.
- A reply that comes without usage, was cut off or was stopped with Esc is counted all the same: its cost is estimated from the bytes that went out and came in, shown as an estimate (`~$1.23`), and `--max-cost` counts it on the high side.
- Usage (tokens in/out/cached, cost when priced) per request; counter caches roll it up ([16](16-systems-tricks.md)).

### Tried on real servers
What a test with a recorded reply cannot show: lol in a real repo against the real server, with several calls in one reply, a tool result over 10 KB, reasoning carried from step to step, a SIGTERM in mid-answer and a resume, a long answer, and a refused request. The replies are fixtures now (`tests/fixtures/sse/openrouter/`, `tests/provider_live_test.cpp`).
| Format, model | Date | Seen |
|---|---|---|
| Responses through OpenRouter (for the try alone: lol asks only `api.openai.com` that way): `openai/gpt-6-luna` | 2026-12-23 | works; sealed reasoning goes back and is cached, cost per call equal to the bill. Found and fixed: a subagent's `prompt_cache_key` was one character too long, a 400; `phase` was dropped |
| Chat through OpenRouter: `moonshotai/kimi-k2.6`, `moonshotai/kimi-k3.1-pro` | 2026-12-23 | works; reasoning goes back, most of the prompt comes from the cache, cost per call equal to the bill. Found and fixed: thinking could not be turned off |
| Chat through OpenRouter: `minimax/minimax-m3`, `minimax/minimax-m3.1-flash` | 2026-12-23 | works, the same way. M3.1 Flash always thinks: asked for no thinking, it gets `low` |

Not tried: the vendors' own hosts (`api.openai.com`, `api.moonshot.ai`, `api.minimax.io`), whose limits and errors are known from their docs. An estimate for a stopped call uses the list price, and OpenRouter lists the price of one of several sellers: such a call was billed a third above it.

## Limits
Fuzzy names can surprise on catalogs full of look-alikes; the one-line resolution and the status line show exactly what runs, and a full ref is always exact.
