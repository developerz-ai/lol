# 02 — Providers, profiles, models

**Plug lol into every token source you have, and mix them in one run.**

## Shape
```
profile   (work, personal, client-x)
 └─ provider   (an endpoint + key + dialect)
     └─ via    (optional: a router's own sub-provider, e.g. multi-ai-router → openrouter)
         └─ model
```
A **model ref** names one: `profile/provider/model`, shortest unique suffix wins.
`work/mar/moonshotai/kimi-k3` · `mar/kimi-k3` · `kimi-k3` · or an alias `kimi`.

## Config — `~/.lol/config.toml`
Hand-editable. Keys go wherever you like: inline `key`, `key_env`, or `key_cmd`. The file is written 0600. lol scrubs every configured key value (and common key shapes) from its logs, `lol.db`, tool output it displays, and `--json` events.
```toml
default = "work/mar/claude-opus-5-5"         # /model overwrites this (also mirrored in lol.db)

[aliases]
kimi = "work/mar/moonshotai/kimi-k3"         # router's OpenRouter account serves it
glm  = "work/zai/glm-5.4"                     # z.ai direct

[profiles.work.providers.mar]                 # multi-ai-router: OpenAI + Anthropic dialects on one URL
base_url = "https://router.example.com"
key      = "mar_live_…"                     # or key_env = "MAR_KEY", or key_cmd = "pass show mar"
dialect  = "anthropic"                        # anthropic | openai-chat | openai-responses; per-model override below
models   = "auto"                             # GET /v1/models; router lists its OpenRouter + z.ai models too

[profiles.work.providers.openrouter]
base_url = "https://openrouter.ai/api/v1"
key_env  = "OPENROUTER_API_KEY"
dialect  = "openai-chat"

[profiles.work.providers.zai]
base_url = "https://api.z.ai/api/coding/paas/v4"
key_env  = "ZAI_API_KEY"
dialect  = "openai-chat"

[search]                                      # optional: web_search backend (default duckduckgo, no key)
backend = "searxng"
url     = "https://search.example.com"

[models."glm-5.4"]                            # per-model facts lol can't discover
context = 200_000
reasoning = "high"
```
- `models = "auto"` → `lol models` fetches and caches the list in `lol.db`. A router that fronts OpenRouter and z.ai simply lists their models; lol doesn't need to know it's nested. For routers that prefix ids (`openrouter/…`, `zai/…`), the prefix is part of the model id, so `mar/openrouter/kimi-k3` just works.
- Any OpenAI-compatible endpoint works with `dialect = "openai-chat"`: OpenRouter, z.ai, DeepSeek, Kimi, Qwen, vLLM, Ollama, LM Studio.
- Env fallback with no config: `ANTHROPIC_BASE_URL`/`ANTHROPIC_AUTH_TOKEN`, `OPENAI_BASE_URL`/`OPENAI_API_KEY`, `OPENROUTER_API_KEY` → an implicit `env` profile. A fresh box works with zero setup.

## Selecting
| How | Scope |
|---|---|
| `/model` → profile → provider → model (fuzzy picker) | persistent default (written to config + `lol.db`) |
| `lol -m kimi` | this run |
| `@model:glm` in a message | the next sub-task / subagent only |
| Plain words: "use kimi k3 from the router's openrouter with glm 5.4 from z.ai" | lol resolves names against the catalog and sets up a **team** |

## Teams — two providers, two models, any mix
A run has **roles**; each role maps to a model ref. Defaults: every role = the main model.
| Role | Does | Typical pick |
|---|---|---|
| `main` | coordinator: plans, routes, judges | strongest reasoning model |
| `worker` | subagents that edit code | fast, cheap, good coder (Kimi K3, GLM) |
| `explore` | read-only search subagents | cheapest with a big context |
| `judge` | goal check in `/feature`, review pass | a *different* model from `worker` (independent read) |
| `compact` | summarising history | cheapest |

```toml
[teams.duo]
main = "kimi"
worker = ["kimi", "glm"]       # list = round-robin across parallel subagents
judge = "glm"
```
`lol -m duo` or "use the duo team". A team mixing providers gets **failover for free**: a 429/402/5xx on one role's model retries on the next model in its list before any output streamed.

## Wire layer
- One streaming client, three dialects (Anthropic Messages, OpenAI Chat Completions, OpenAI Responses), one internal message format. Tool calls normalised.
- Prompt caching on where the dialect supports it (`cache_control` on system prompt + tool defs + last turn).
- Usage (tokens in/out/cached, cost when priced) recorded per request in `lol.db`; `/usage` sums it per profile/provider/model.
- No silent fallback across *profiles*: a work key never spends a personal account. Failover stays inside the role's list.

## Limits
Model capabilities (context size, tool-calling quirks) are best-effort from `/v1/models` + the `[models]` table; a wrong entry gives a provider error, never a silent truncation.
