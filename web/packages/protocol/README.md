# @web/protocol

The one description of what travels between the browser, the relay, the hub and a lol with a link (`docs/idea/19-web.md`, `docs/idea/15-contracts.md` § 14). Types and pure functions only: both ends import it.

| File | Holds |
|---|---|
| `src/model.ts` | what the relay knows: boxes, sessions, providers |
| `src/wire.ts` | requests, answers and pushes on the WebSocket, binary terminal frames |
| `src/notice.ts` | the relay's message to the hub, where both have to agree |
| `src/link.ts` | what lol writes to `events.jsonl` and `state.json`, and reads from `in` |
