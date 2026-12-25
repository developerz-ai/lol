# 028 — `lol connect <url> [profile]`: one approval, and routers that mix

**Context.** `lol init <url>` ([026](026-init-url.md)) needs no key to copy, but still asks a name and a default model. Somebody with two routers has to know that `work.router` is the name to type. After that the two hardly met: the names in a prompt found the other profile's models, and nothing said so. A router whose key was a variable that this terminal did not have was gone from `/model` but for a line above the list.

**Decision.** One new subcommand, `lol connect <url> [profile]`. It signs in and asks nothing.

- **The provider is `<profile>.router`**, or named after the host without a profile. The same address in that profile gets the new key in place of the old one. A profile whose `router` is at another address is refused before the sign-in: a key is never replaced by one of somebody else's server.
- **The default model stays.** Only where there is none, or its provider is gone, it is the strongest coding model of the new list, as on a first run.
- **lol opens the browser itself** where one may be: a terminal, a screen, no ssh. The link and the code are printed all the same. Nothing is pasted back: lol fetches the key as soon as it is approved.
- **The router decides how long the key lives**, and the page lets the person choose. lol says until when, and `lol connect` again is the renewal.
- **Every `fix:` line names it.** `lol init <url>` works as before, and `lol init` is the menu for everything else.
- **Mixing is by words.** Main stays in the profile in use, and so does all that lol picks by itself. "workers gpt from work" takes the other router's for that. Main is told which other providers there are, and that they are for a model the user asks for there. A `model:` in a repo's file is not the user's word: it does not leave the profile unless it names another.

**Why not the alternatives.**
- *Only `lol init <url> --profile work`*: the short way would be the longer one to type, with a flag to remember.
- *`lol login`*: it signs in to lol, which has no account. It names `lol connect` now.
- *Auto staff over all profiles*: cheaper on some days, but it would send one org's code through the other's accounts without anybody having said so.

**Consequences.** This takes back what 026 said against a subcommand: with two routers the second way is the one people use, and the first is the menu. `lol connect the form to the API` stays a prompt: more than one word after it is a prompt unless the first is an address.

2026-12-25
