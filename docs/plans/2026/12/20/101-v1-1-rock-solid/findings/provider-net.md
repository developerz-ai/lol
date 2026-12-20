# Findings: providers and network

| ID | Where | Problem → hint | Test |
|---|---|---|---|
| NP5 P1 | `provider.cpp:273-277` | HTTP 200 with a body that is no SSE (JSON error, login page) reads as a cut stream and its text is lost: a first contact exits 2 with "check the URL and the network"; after one good reply lol waits for ever, retrying → zero events: keep 64 KB of the body; a JSON `error` is mapped like an in-stream one, anything else is `broken` with its first line and content type | one good reply, then 200 + JSON 402 ends the run with the message |
| NP6 P2 | `provider.cpp:231-236` | A complete reply is thrown away and paid again when the read fails after the terminal event → stop reading at the dialect's terminal event | fixture, then timeout → Message |
| NP7 P2 | `net/sse.cpp:124-131`, `provider.cpp:259-271` | A body that ends mid-line is fatal → an error raised by `finish()` is `truncated` | every fixture cut at each byte of its last event |
| NP8 P2 | `openai_chat.cpp:369-386` | Two calls reusing index 0 with different ids merge → a new id starts a new call | two calls, parsed args |
| NP9 P2 | `quirks.cpp:42-58,162-212`, `provider.cpp:140-185` | Quirks are learned from any mention in any 400, per host, for good → learn only when the error names a parameter lol sent; store deltas under `quirks:v2:<host>:<model>` with 7 days' life | table of real 400 bodies → expected change, "none" included |
| NP10 P2 | `router.cpp:165-166` | `Retry-After: 0` removes the backoff, and a hive retries in step → `max(retry_after, ladder)` ± 20 % | sleeps ≥ 1, 2, 4, 8 s; two seeds differ |
| NP11 P2 | `https_client.cpp:1121`, `.hpp:44` | The first byte shares the 120 s idle limit: a local model loading, or long thinking, is retried from zero → `first_byte_timeout` 10 min for model calls; 120 s between chunks stays. Spec 16 § Sockets | answers after idle + δ → ok |
| NP12 P2 | `fuel.cpp:70-76,453-478` | A park has no upper bound → a reset more than 8 days ahead is no reset; absolute resets use the response's `Date` | 10^8 s → error surfaces |
| QA3 P2 | `openai_chat.cpp:101-109` | Claude over Chat marks the cache on the last `user` message, so a tool loop never caches → mark the last message with content, where the host takes it on `tool` | golden that ends in a tool result |
| QA6 P2 | `request.hpp`, `router.*`, `staffed_model.cpp:130`, `model_hub.cpp:697-725` | Four copies of the transcript live through each reply → messages are shared and const in `Request`. One-line change at `agent/loop.cpp:864` by seat loop | bench: RSS with 6 agents × 1 MB history |
| NP13-18 P3 | `openai_chat.cpp:331,375,382`, `https_client.cpp:411,763,1054`, `proxy.cpp:86-131`, `catalog.cpp:760` | typed content parts and object arguments; unique synthetic call ids; refuse CR/LF in a header value and name the header; drop the `[network] ca_file` hint (no such key); CIDR in `NO_PROXY`, `ALL_PROXY`; gzip for model lists | one case each |
| AL1b | `catalog.cpp:499-513` | Anthropic's "input length and max_tokens exceed" text and a bare `context_length_exceeded` are not seen as an overflow → match them, and any 400/413 about context length without a number | table |

## Through multi-ai-router
Findings RT1-RT13, the cache table and the router-side issues: [router.md](router.md).
