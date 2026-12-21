# Providers

A provider is a URL and a key. `lol init` writes them to `~/.lol/config.toml` and checks each one live; you can also write the file by hand. Every recipe below is one table in that file. A key can be the key itself, `"$VAR"` (an environment variable) or `"!pass show name"` (a command that prints it); no `key` line means no key is sent.

lol finds the rest itself: the API format, the model names, their context size, output limit and prices ([how](../idea/02-providers-and-profiles.md#everything-else-automatic)).

## A router in front of many accounts (multi-ai-router)
Most runs go through a router like multi-ai-router: one URL, one key, many accounts and vendors behind it.
```toml
[router]
url = "https://router.example.com"
key = "$ROUTER_KEY"
```
What lol does for a router:

- **One account per agent.** Every model call carries a session key (`x-session-id`). The router keeps each agent's conversation on one account by it, also after a retry, a summary or `lol -c`, so the account's prompt cache stays warm. The key is a hash with a secret in it: it names no path, no repo and no person, and no two routers see the same one.
- **Caching.** For Claude models lol marks the prompt for caching, and asks for the 1-hour cache when an agent waits long, so a slow CI run doesn't pay for the whole context again. Other models cache on their own. The router's model list and `/v1/catalog` (windows, output limits, prices) are kept for 6 hours.
- **The pool.** The status line shows how many accounts are ready: `pool 4/5 ready, 1 needs login`. When none is, the run waits for the first to come back and goes on by itself.
- **A refusal no wait can cure** (every account needs a login) ends the run at once with the router's message, which names the fix.
- **Slow first bytes.** lol waits up to 10 minutes for the first byte of a reply, so it doesn't cancel one the router is still moving to another account.

Behind one router, lol picks the API format by the model's name (Anthropic for Claude models, OpenAI for the rest), not by the account that serves it: see the [limits](../idea/00-thesis.md#limits).

## OpenRouter
```bash
export OPENROUTER_API_KEY=…
```
That is all: it becomes the provider `env.openrouter`, and `openrouter/<id>` names its models in `/model` and `-m`. Or `lol init`, preset 1. lol asks OpenRouter to route only to hosts that accept tools and every parameter sent, and marks Claude models for caching. Free models work too; their 429s are waited out like an outage.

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
Unlike the four keys on [Start](start.md#give-it-a-key), `DEEPSEEK_API_KEY` is not picked up without this table.

## Ollama
`lol init`, preset 6, or:
```toml
[ollama]
url = "http://localhost:11434/v1"
```
No key. Pick a model that can call tools, and give the server a context window big enough for agent work (Ollama's default is small; raise it on the server, e.g. `OLLAMA_CONTEXT_LENGTH`).

## vLLM
```toml
[vllm]
url = "http://localhost:8000/v1"
key = "$VLLM_API_KEY"   # only if the server was started with --api-key
```
Start the server with tool calling on (`vllm serve <model> --enable-auto-tool-choice --tool-call-parser <parser>`), or the model can't use lol's tools. On `localhost` lol starts from the settings local servers need; on another host it learns them from the first request the server refuses.

## Several providers at once
Each table is a provider; a dotted name groups them into a profile (`[personal.zai]`), and a work profile never spends a personal key. Which model each role runs on, and what stands in when one goes down: [Models and cost](models-and-cost.md).
