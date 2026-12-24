# 026 — `lol init <url>`: sign in to a router, no key to copy

**Context.** A router hands out keys in its console. To use one, somebody opens the console, makes a key, copies it, starts `lol init`, answers four questions and pastes it, on every machine. lol often runs on a remote box over ssh, with no browser there and no way back to a port on it.

**Decision.** `lol init` takes the url: `lol init router.example.com`. It asks that origin whether it has the OAuth 2.0 device grant (RFC 8628, found by RFC 8414). If so, it prints a link and a short code, and waits. The person opens the link in any browser, signs in, picks what this key may use and approves. The router then gives lol a key of its own, and lol checks it and saves it, as `lol init` does with a typed one.

- **It is an argument of `lol init`, not a new subcommand**: `lol login` keeps naming `lol init`. Any other server has no such sign-in, so there the url leads to the key prompt, and one command is right for every provider.
- **A provider that is configured at that origin gets the new key in place of the old one**, and nothing else is asked. So the `fix:` line for a missing or refused key is this command with its url.
- **What the server says is not trusted.** The endpoints must be at the origin that was typed. The link must be https, or on this machine, and in plain characters, as it goes to a terminal. The key may hold only what a bearer token can: a config key that starts with `!` is a command. Whatever else it says, a model's id too, is shown without control characters.

**Why not the alternatives.**
- *A redirect to localhost*, as most CLIs sign in: it needs a browser on the machine lol runs on.
- *A setup command to copy from the console*: a key in a shell history, and still a console to open first.
- *A subcommand* (`lol connect`): a second way to add a provider, to be learned beside the first.

**Consequences.** One more thing a router can do, and nothing lol needs: a key from the console works as before (`r <name>` in `lol init`, or by hand). Each sign-in makes a key on the router: a replaced one stays valid there until somebody revokes it. A router that answers under several addresses has its sign-in at one of them, and lol names that one.

2026-12-24
