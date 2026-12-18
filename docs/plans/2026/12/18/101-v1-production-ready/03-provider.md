# 03 — provider: errors, OpenRouter, quirks, auth, failover

Depends on: 01. Owns:
- `src/lol/provider/{dialect_util.hpp,anthropic.cpp,openai_responses.cpp,openai_chat.cpp,quirks.*,endpoint.*,router.*}`
- `src/lol/config/env_profile.*`
- `src/lol/app/{model_hub,observers}.*`
- `tests/provider_*`, `tests/config_*`

## Steps
1. **In-stream error types** (`dialect_util.hpp:117-135`).
   - Map `not_found` → 404, `billing`/`credit` → 402, `request_too_large`/`context_length` → 413.
   - An unknown type → 400 with the provider's message, returned at once. Only overloaded and api errors stay 5xx.
   - Test: an overflow reported in-stream reaches compact-and-resend (`agent/loop.cpp:310`).
2. **`require_parameters`.** Set it in `anthropic.cpp:152` and `openai_responses.cpp:113` for OpenRouter hosts (spec `15:33`).
3. **Quirks.** `learn_from_400` learns `tools_with_tool_history`, `tool_result_name` and `assistant_after_tool_result` from each one's known 400 text (`quirks.cpp:86-170`). Each gets a fixture.
4. **Auth.**
   - `ANTHROPIC_AUTH_TOKEN` is sent as `Authorization: Bearer`. `ANTHROPIC_API_KEY` stays `x-api-key` (`config/env_profile.cpp:26`, `endpoint.cpp:395-399`).
   - Fix the stale status set in the comment at `router.hpp:4`.
5. **Failover.**
   - A model ref takes a fallback list (`/model a, then b`, or config `fallback = [...]`). The words are parsed in `model_hub.cpp`.
   - `Router::create` gets every target (`model_hub.cpp:190`).
   - `Ledger::on_failover` records the switch and tells the screen (`observers.cpp:257`).
   - Write the decision record for the new words: CLAUDE.md requires one for each new flag or concept.

## Tests
- `ctest -R 'provider|quirk|failover|env_profile'`. Each step starts with its failing case.

## Done when
- The tests above pass, along with `bin/check src/lol/provider src/lol/config src/lol/app/model_hub.cpp`.
- A live smoke run with a dead first host (`127.0.0.1:9`) then OpenRouter reaches a reply and shows `▶ failover`.
