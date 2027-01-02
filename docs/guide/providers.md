# Providers

A provider is a URL and a key. `lol init` writes them to `~/.lol/config.toml` and checks each one live; you can also write the file by hand. Every recipe below is one table in that file. A key can be the key itself, `"$VAR"` (an environment variable) or `"!pass show name"` (a command that prints it); no `key` line means no key is sent.

lol [finds the rest itself](../idea/02-providers-and-profiles.md#everything-else-automatic): the API format, the model names, their context size, output limit and prices.

## Pool your subscriptions and keys
Two Claude plans, a ChatGPT plan and an API key can work as one provider. [multi-ai-router](https://github.com/developerz-ai/multi-ai-router) is a server you run yourself: you add the accounts to it once, and it gives you one address and one key. When a plan reaches its limit, the router sends the next request to another account that has the model. The logins stay on your server. Pool accounts that are yours to use that way: each plan has its own terms.

Read Anthropic's before you add a Claude plan. Its [legal page](https://code.claude.com/docs/en/legal-and-compliance) says, `As of 2027-01-01`, that the sign-in of a plan "is designed to support ordinary use of Claude Code and other native Anthropic applications", and that third-party developers may not "route requests through Free, Pro, Max, or Ultra plan credentials on behalf of their users". It may enforce that "without prior notice". Whether a router you host for yourself falls under it is for you to settle with Anthropic.

**Point lol at it.** Start the router and add your accounts ([its quick start](https://github.com/developerz-ai/multi-ai-router#-quick-start)), then give lol its address:
```
$ lol connect router.example.com
  your browser opens; sign in and approve, here or on any other machine:
    https://router.example.com/connect?code=WDJB-MJHT
  the page shows the code WDJB-MJHT · valid for 10 min · waiting…
  signed in · the key works until 25 Mar 2027
  ✓ router: 4 models (claude-opus-5-5, claude-sonnet-5-5, gpt-6.2-sol, …)
  ✓ saved /home/me/.lol/config.toml (0600) — run `lol` in any repo
  main model: router/claude-opus-5-5 (change it: /model)
```
Sign in to the router, compare the code and approve: lol goes on by itself, there is nothing to paste. The link works in any browser, on your phone too, so lol can run on a remote machine that has none. The page has everything ticked and a key that lasts 90 days; you can leave out providers or accounts, or choose another time, also never. The router makes a key for this machine, and lol saves it. You can change or revoke it in the router's console.

Run the same command again when the key has expired, or to choose other accounts: the provider keeps its name and gets the new key. The old key stays valid on the router until you revoke it there.

A router without this sign-in, such as an older multi-ai-router, is asked for a key instead: create one in its console. To use a key of your own on any router, for example from a variable, write it by hand in `~/.lol/config.toml`:
```toml
[router]
url = "https://router.example.com"
key = "$ROUTER_KEY"
```

**What lol shows of the pool.** `/usage` has it, by how each source is paid:
```
 account  router · pool 3/5 ready, 1 needs login
 subscriptions
   ChatGPT             2 of 2 ready          5h 38% used, resets 14:05 · week 61% · 1.2M tok today
   z.ai                1 of 2 ready          1 needs login
 API
   OpenRouter          cooling until 13:13   $3.10 today
```
How much of a plan's window is used, and what your key used today, comes from a multi-ai-router that tells it (2.99 or newer); an older one shows only which accounts are ready. `/model` has the same facts over each source's models. In a big run the status line shows it too. lol reads it in the background, every 5 minutes while it works, so no request waits for it. `/usage` gives the router a moment, and says `not known yet` when it has not answered by then.

**When an account can't go on:**

| What happened | What lol does |
|---|---|
| one account reached its limit | nothing: the router takes another one |
| every account that serves the model reached its limit | the run waits and goes on by itself, and says for what: `⏸ work.router/glm-5.4 is out of fuel until 13:18: team plan`. A worker waits only for a limit that ends within the hour; else its work goes to another model at once |
| one account needs a login | `/usage` says so, the others go on |
| no account is left without a login | the run ends with the router's message, which says where to log in. `lol -c` goes on after that |

**Which model for which role.** Pick the strongest model of your best plan with `/model`: it plans, decides and talks to you. lol gives the other roles to other models of the pool by itself: the code to a cheaper one, the check to one of another family ([who runs on what](models-and-cost.md#who-runs-on-what)). A plan's limit counts tokens, and the workers use most of them. To keep them on another plan or key, say so in the task: "… workers on glm" ([more wordings](models-and-cost.md#say-it-in-the-task)).

**What lol does to save the pool's tokens:**
- Each agent stays on one account, also after a retry or `lol -c`, so the account's prompt cache stays warm. lol sends a session key for that (`x-session-id`). It is a hash: it names no path, no repo and no person.
- lol waits up to 10 minutes for the first byte of a reply. The router may still be moving it to another account.
- GPT models on a ChatGPT plan or an OpenAI key are asked in Anthropic's format, because only there the router gives GPT's reasoning back to it. lol knows from the router's model list which models those are.

**Limits.** The router's list says which vendor is behind a model name of your own (`fast`, `team-default`). If it doesn't, lol learns that from the first reply, and that first request goes without the vendor's special settings. A name that moves to another vendor later is noticed when the list is read again, after 6 hours at most.

## OpenRouter
```bash
export OPENROUTER_API_KEY=…
```
That is all: it becomes the provider `env.openrouter`, and `openrouter/<id>` names its models in `/model` and `-m`. Or `lol init`, preset 1. lol asks OpenRouter to route only to hosts that accept tools and every parameter sent, and marks Claude and Qwen models for caching. Free models work too; when their daily limit is reached, the run waits for the next day. `/usage` shows what is left of the key's credit limit, if you gave it one: ` account  openrouter · $41.70 of $50 left`.

An open model has many hosts at OpenRouter, some ten times as expensive as others. lol asks for the cheapest. For another choice, say so in `~/.lol/config.toml`:
```toml
[openrouter]
url = "https://openrouter.ai/api/v1"
key = "$OPENROUTER_API_KEY"
sort = "throughput"      # the fastest; or "latency", "balanced" (OpenRouter's own mix), "price"
```
Or for one model, in words: `/model glm from openrouter, fastest`, and `cheapest` for the other way. lol then shows the model as OpenRouter writes it, `z-ai/glm-5.4:nitro` (`:floor` for the cheapest). A fast host can cost several times as much: the same small job on DeepSeek V4.1 Flash cost three times as much on the fastest (2026-12-25).

## z.ai
```bash
export ZAI_API_KEY=…
```
It uses the coding plan's URL, `https://api.z.ai/api/coding/paas/v4`. Or `lol init`, preset 2. GLM's reasoning is sent back with each step, as z.ai asks.

## DeepSeek
`lol init`, preset 5: Enter at the key prompt takes `$DEEPSEEK_API_KEY`. By hand:
```toml
[deepseek]
url = "https://api.deepseek.com"
key = "$DEEPSEEK_API_KEY"
```
Unlike the four keys that [need no config](start.md#give-it-a-key), `DEEPSEEK_API_KEY` is not picked up without this table.

## Ollama
`lol init`, preset 6, or:
```toml
[ollama]
url = "http://localhost:11434/v1"
```
No key. Pick a model that can call tools, and give the server a context window big enough for agent work (Ollama's default is small; raise it on the server, e.g. `OLLAMA_CONTEXT_LENGTH`).

### On another machine
Without a key, plain `http://` works on your own network:
```toml
[ollama]
url = "http://192.168.1.20:11434/v1"   # or http://nas.local:11434/v1
```
From inside a container, the machine it runs on is `http://host.docker.internal:11434/v1` (on Linux, start the container with `--add-host=host.docker.internal:host-gateway`). By default Ollama listens on its own machine only: start it with `OLLAMA_HOST=0.0.0.0`.

Your own network means a private address (`10.…`, `172.16.…` to `172.31.…`, `192.168.…`), `host.docker.internal` or a name that ends in `.local`. Anybody on that network can read along. With a key, or to any other host, lol refuses plain `http://`. Use `https://`, or a tunnel, and then the URL with `localhost`:
```bash
ssh -N -L 11434:localhost:11434 192.168.1.20
```

## vLLM
```toml
[vllm]
url = "http://localhost:8000/v1"
key = "$VLLM_API_KEY"   # only if the server was started with --api-key
```
Start the server with tool calling on (`vllm serve <model> --enable-auto-tool-choice --tool-call-parser <parser>`), or the model can't use lol's tools. On `localhost` lol starts from the settings local servers need; on another host it learns them from the first request the server refuses. [On another machine](#on-another-machine), a server with `--api-key` needs `https://` or a tunnel.

## Several providers at once
Each table is a provider; a dotted name groups them into a profile (`[personal.zai]`), and a work profile never spends a personal key unless you name one of its models ([switch between them, or mix](#two-orgs-two-routers)). Which model each role runs on, and what stands in when one goes down: [Models and cost](models-and-cost.md).

## Two orgs, two routers
You work for two orgs, and each pools its accounts behind [a router of its own](#pool-your-subscriptions-and-keys). Connect to each under a profile of its own:
```bash
lol connect router.work.example.com work
lol connect router.example.com personal
```
Each asks for one approval in the browser and nothing else. By hand it is two tables in `~/.lol/config.toml`, `[work.router]` and `[personal.router]`, each with `url` and `key`.

Then say which one you are on:
```
$ lol use personal
using personal: personal.router/claude-opus-5-5
$ lol use
  work      work.router/glm-5.4
* personal  personal.router/claude-opus-5-5
```
It holds for every repo until the next `lol use` or `/model`. lol does not look at whose repo it is in, so switch before you start in the other org's: its code goes to the router in use. The first line of a session names it: `lol · personal.router/claude-opus-5-5 · ~/src/app`.

Going back to a profile brings back the model it had when you left it with `lol use`. A profile new to `lol use` starts on its strongest coding model. `lol use p` is enough when only one profile starts with `p`. A session that is open keeps its model, and so does one you go on with (`lol -c`). For one run, name the model: `lol -m work.router/glm-5.4`.

**Mix them in one task** by saying so. With your main model on `personal`:
```
❯ /goal build the import page, workers gpt from work
```
Your model plans and decides on the personal router, the workers run on the GPT models of the other one. Any words that name a model do: `gpt from work`, `work/gpt`, `work openrouter hy4 flash`. "Plan with my claude, then work with hy4 flash from work or something like that" is fine too: your Claude is the one you picked with `/model`, and when the other router lacks a model, lol takes the nearest one it has there, never one of another account. It works the same with an OpenRouter key or any other provider beside a router (`kimi k3 from openrouter`). Without such words everything stays in the profile you are on.
