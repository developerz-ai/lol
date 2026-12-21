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

- **Session key.** Every model call carries `x-session-id: <id>:<agent>` (`<id>:main`, one of its own for each helper, `<id>:judge`). The router keeps each agent's conversation on one account by it, across retries, compactions and `lol -c`, so the account's prompt cache stays warm and the model's signed thinking reaches the account that signed it. The same account is not enough for a signature: thinking is valid only behind the exact conversation it was written after, so lol sends it back only while that prefix is unchanged and drops it from where a compaction (or any rewrite) changed the history. `<id>` is a hash of the router's host and a random secret stored with the session: two hosts never see the same id, and it holds no path, name or row number.
- **What is cached.** On the account: the prompt. For Claude models lol marks the system prompt, the tool list and the last message for caching, and asks for the 1-hour cache once an agent has waited more than 4 minutes (or from the start for a main agent with helpers), so a long CI wait does not rewrite the whole context. The parts of the system prompt that change (date, git counts, staff) go last, after the mark. The judge's one-off calls are not marked. Other models cache on their own. On your machine lol caches the router's model list for 6 hours, with its `/v1/catalog`: each model's window, output limit and prices, which win over the public catalog.
- **The pool.** After the model list lol reads `GET /v1/providers` and shows how many accounts are ready in the status line, e.g. `pool 4/5 ready, 1 needs login`. When no account is ready, the run waits for the earliest one to cool down and goes on by itself.
- **The router's own refusals.** When the router says a request cannot succeed (every account needs a login, an upstream refused its key), the run ends at once with the router's message, which names the fix. When it says when to come back, lol waits that long.
- **Slow first bytes.** A router gives each account minutes to start a reply before it tries the next; lol waits up to 10 minutes for the first byte of a model call, so it does not cancel a reply the router is still moving to another account.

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
