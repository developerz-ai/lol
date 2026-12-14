# 05 — Provider

> Part of [overview.md](overview.md). Depends on: 02, 03.

## Files to change (all new)
- `src/lol/provider/message.hpp` — contracts § 1 types (+ JSON (de)serialisation for the store).
- `src/lol/provider/provider.hpp` — `co_await stream(const Request&, EventSink&) -> expected<Message>`; `Request{model, system, messages, tools, max_tokens, reasoning, cache_key}`.
- `src/lol/provider/anthropic.cpp`, `openai_chat.cpp`, `openai_responses.cpp` — dialect encoders/decoders (contracts § 2).
- `src/lol/provider/quirks.{hpp,cpp}` — compat flags: host-based defaults + learned-on-400 cache in `lol.db` (research `coding-agents.md` § 4 pi list).
- `src/lol/provider/probe.{hpp,cpp}` — API format detection per provider, cached.
- `src/lol/provider/catalog.{hpp,cpp}` — `GET /v1/models` per provider, normalise ids; metadata from the provider list, else models.dev (cached 24 h), else learned from context-overflow errors; fixtures for each source.
- `src/lol/provider/fuel.{hpp,cpp}` — fuel readings: multi-ai-router pool status (+ `/events` SSE), OpenRouter `/api/v1/key`, rate-limit headers; out-of-fuel → park until the earliest reset, then resume (`02` § Fuel).
- `src/lol/provider/router.{hpp,cpp}` — role → model list, retry-before-first-byte, failover inside the list, never across profiles; usage + cost events.
- `tests/fixtures/sse/<provider>/*.sse` — recorded streams (text, tool calls, parallel tool calls, thinking, errors, 429 with retry-after) for anthropic, openrouter, z.ai, deepseek, a vLLM-style endpoint.

## Steps
1. Message model + JSON round-trip.
2. Each dialect: encoder golden tests (request JSON) and decoder fixture replay through the local test server from slice 02.
3. Quirks applied in encoders only; table-driven tests per host default.
4. Router: failover test (first model 429 ×5 → second model answers; output already started → no failover, error surfaces).
5. Thinking replay rules (same provider keeps, different provider drops).

## Tests
`tests/provider_*_test.cpp` with fixtures; a manual `tests/live/` script (not in the gate) hitting real endpoints from `~/.lol/config.toml`.

## Done when
All fixtures decode to identical internal `Message`s per scenario across dialects; a live smoke against the owner's router, OpenRouter and z.ai streams text + a tool call.
