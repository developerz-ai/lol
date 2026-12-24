# 024 — `lol use <profile>`: one switch between profiles, for every repo

**Context.** Somebody who works for two orgs has two routers, and two profiles in `config.toml` ([02](../idea/02-providers-and-profiles.md)). A run never mixes them, but which one a run starts on hung on the last `/model` pick: changing sides meant opening lol and finding a model of the other profile by name. Forgetting it bills the wrong org, and sends one org's code through the other's router.

**Decision.** One new subcommand. `lol use work` makes a model of `work` the default for new sessions in every repo: the one `work` had when `lol use` last left it, else its strongest coding model, as a first run picks it. `lol use` alone lists the profiles and marks the one in use.

- **`default_model` in `lol.db` keeps its meaning**, so `/model`, `-m` and a resumed session work as they did, and an older 1.x opens the database and starts on the model of the last switch.
- **`lol use` with more than one word after it stays a prompt** ("use tabs in the Makefile"), as in 1.4 ([014](014-v1-stability.md)).

**Why not the alternatives.**
- *Follow the repo's org* (read the owner of `origin`, remember a profile for each): considered, and turned down by the owner of lol as too much. It needs rules for forks, several remotes and ssh aliases, and a second place where the default can come from.
- *A flag* (`--profile`): said again at every start. For one run there is `-m`.
- *Only `/model`*: it needs a session and the name of a model, when the question is whose account pays.

**Consequences.** Nothing warns when lol starts in a repo of the other org: the first line of a session names the profile with the model, and the user switches. A `/model` pick in another profile does not note the model it leaves, so a later `lol use` back takes an older one or the strongest, and prints which.

2026-12-24
