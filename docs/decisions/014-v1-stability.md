# 014 — What v1 promises: the surface scripts and saved state depend on

**Context.** v1.0.0 tells users they can build on lol: wire `lol -p` into a script, parse `--json` in a dashboard, keep a `config.toml`, keep months of sessions in `lol.db`, keep a repo's `.claude/`. Before v1 any of those could change in a minor release. SemVer only means something once the public surface is named, and naming too much would freeze what should keep improving every week: the prompts, the tools the model sees, how the screen looks.

**Decision.** From v1.0.0, a breaking change to any of these needs a major version:
- **Every flag and exit code** in [01-cli](../idea/01-cli.md): a flag keeps its name and meaning, an exit code keeps its meaning (`0` done and verified · `1` stopped with a reason · `2` config or provider error · `3` budget exhausted · `4` needs input, [017](017-ask-at-the-start.md)). Adding a flag still needs a decision record ([003](003-five-commands.md)).
- **The `--json` events** in [15 § 6](../idea/15-contracts.md): an event type or a field is never removed or renamed, and a field never changes type. New event types and new fields may appear in a minor release, so a reader ignores what it does not know.
- **The config file keys** of `~/.lol/config.toml` ([02](../idea/02-providers-and-profiles.md)): a key is never removed or renamed, and a file v1.x accepted is accepted by every later v1.
- **`lol.db` upgrades** ([07](../idea/07-storage.md)): the schema only moves forward. A newer lol opens and migrates any database an older v0.1 or v1 wrote without losing a session, a usage row or a cached catalog, and `-c` resumes after the upgrade. Migrations are append-only; a shipped one is never edited.
- **The paths under `.claude/` that lol reads** ([004](004-claude-dir-is-home.md)): `commands/`, `skills/`, `agents/`, `worktrees/`, and `CLAUDE.md` beside them. lol may read more paths in a minor release, never fewer.

Not part of the promise, and free to change in any release: the prompts and skills, the tools offered to the model and their parameters, the status line, panel and other screen output, the wording of messages, the models a role picks by default, the defaults of budgets and caps, and anything marked planned or listed in [00 § Limits](../idea/00-thesis.md).

A change that must break the promise is held for the next major version; a security fix that cannot wait may break it in a minor release, with a Breaking entry first in the release notes and its reason.

**Consequences.**
- What breaks opens the version's file in `docs/changelog/`, as a paragraph `**Breaking:** …` with its reason, and so the release notes made from it. `ci/release-preflight.sh` refuses a tag without it when a commit since the last release says `!` in its subject or `BREAKING CHANGE:` in its body, so a break is never buried.
- The `lol.db` promise is a test, not a sentence: `tests/store_upgrade_test.cpp` (in every `bin/check`) opens databases written by v0.1.0 and v0.1.3 (`tests/fixtures/db/`, each built from its tag's own migrations) with the current code. The migrations run, the schema equals a fresh database's, every row is kept, `-c` finds the unfinished run, and a database from a newer lol is refused with a pointer to `lol update`. Each release that changes the schema adds its own fixture.
- The reviewer ([.dz/maintainer/reviewer.md](../../.dz/maintainer/reviewer.md)) flags a break of this list without a major version.
- Model-facing tools keep improving between minors; a script that wants a stable surface reads `--json` and the exit code, not the transcript.

2026-12-18
