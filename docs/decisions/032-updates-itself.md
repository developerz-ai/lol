# 032 — lol updates itself

**Context.** Until 1.11 the REPL looked for a new release once a day and showed a line, `lol X available · lol update`; [11](../idea/11-release-and-site.md) said "never auto-installs". Releases come several times a week, and whoever does not type the command works with faults that are mended. The owner changed the rule: the binary updates itself.

**Decision.** The same check, at most once a day at the start of a REPL, also installs what it finds, and says so in the same place: `lol X installed · the next start has it`. The session goes on with the version it was started with.

- **By `lol update`, nothing else.** The REPL starts its own binary with that command, so the signature, the checksum, the smoke test and the atomic rename are the ones every release is tested with before it is published. The process has no terminal, no provider key and no `GITHUB_TOKEN`. It ends when the REPL does; after a `kill -9` of that it finishes alone, within 30 minutes.
- **Left alone, with the old line:** a pre-release or a build by hand (a version with a `-`), a binary of a package manager, a directory lol cannot write, and another major version, which may break what [014](014-v1-stability.md) promises.
- **A failure** leaves the old binary and the old line; why is in `~/.lol/logs/`. One try per version and day for each copy of lol; one that ended because lol was closed is none.
- **Only the REPL.** `lol -p`, `--json` and the subcommands never look: a script or a CI job keeps the version it was given.
- **Off with `LOL_NO_UPDATE_CHECK=1`**, which turned the check off before: no new flag, command or setting.

**Why not the alternatives.**
- *Update in the REPL's own process*: the compressed and the unpacked binary would both be in its memory, which has a budget.
- *Ask first*: a question at the start, for something whose answer is nearly always yes.
- *Install for the running session too*: a run would change its prompts and tools halfway.

**Consequences.**
- A release that is made the latest reaches every REPL started from then on within a day, unasked. What `release.yml` proves before that counts for more: a bad one is mended by the next version, never by taking it back.
- `lol.db` only moves forward. After an update that migrates it, an older lol that is still open goes on with its session and its runs, but cannot open another one: `/clear` and `/resume` then name the command for the new lol (`lol --resume=id:83`, or its path where `lol` is another one). Other older copies of lol on the same `~/.lol` need the update too.
- `lol update` could find a newer release than the check did, another major version among them. So lol tells the process it starts that nobody typed the command (`LOL_UPDATE_UNASKED`, set for that one process, no setting), and `lol update` then refuses another major version itself.

2026-12-26
