# @web/relay

Read first: `docs/idea/19-web.md` (the spec), `README.md` here, `packages/protocol/src/wire.ts` (the contract).

- **A member reaches only their own.** Every request goes through `Member.host` or `Member.hostOf`, every statement in `store/member-store.ts` names the member. `src/isolation.test.ts` has a line per request and does not compile without the new one.
- **A slow page costs no memory.** State goes out with `Page.push(key, …)`: while the socket is full only the latest per key is kept. A stream is a `Flow` that can be paused. Nothing else may queue.
- **One takes nothing from the others.** Whatever somebody can ask for many times has a bound, counted by member, or by address before `hello` (`src/limits.test.ts`; the numbers stand in `README.md`). The relay is one thread, and small.
- **What a member is told is a `refuse(code, message, fix)`**: plain words, what to do. Any other error is a fault of the relay: it is logged, and the page only learns that there was one.
- **Never log what was sent.** A request can hold a key or a password. `log(line, thrown)` takes our words and the error, not the frame.
- **Addresses are typed by strangers.** A connection to one goes through `Dial` (`reach.ts`), and to the address it returns.
- **`src/store/schema.ts`: a released step is never edited.** A change is a new step.
- `src/box/port.ts` is the only thing the two halves share. Nothing outside `src/box/` knows SSH, nothing inside knows members or sockets.
- `src/` acts on nothing when it is imported: Ultimate's tools import all of it. The program is `main.ts`.
- `dev/` and `src/testing/` are not in the image (`docker/relay.Dockerfile.dockerignore`).
