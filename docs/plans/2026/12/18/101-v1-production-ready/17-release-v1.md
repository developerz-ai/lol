# 17 — v1.0.0: production ready (wave E)

Depends on: every earlier slice merged, M7 (slice 15) committed, and main green on `heavy bin/check`. Owns:
- `SECURITY.md` (new)
- `docs/decisions/014-v1-stability.md` (new)
- `tests/store_upgrade_test.cpp`, `tests/fixtures/db/**`
- `ci/release-notes.sh`
- `docs/guide/upgrading.md` (new)

## Steps
1. **What v1 promises (decision 014).** A breaking change to any of these needs a major version:
   - every flag and exit code in `01-cli.md`
   - the `--json` events and their fields (15 § 6)
   - the config file keys
   - `lol.db` upgrades: the schema only moves forward, and a newer lol never breaks an older database
   - the paths under `.claude/` that lol reads
   
   Prompts, tools and the shape of the status line are not part of the promise.
2. **Upgrade test.**
   - Commit `lol.db` fixtures written by v0.1.0 and v0.1.3, with sessions, usage, catalog and kv rows.
   - `tests/store_upgrade_test.cpp` opens each with HEAD: migrations run, `-c` resumes, nothing is lost (`store/db.cpp:71-84`).
   - The test runs in every `bin/check` from now on.
3. **`SECURITY.md`.**
   - How to report a problem (GitHub private advisory).
   - What yolo means for threats (decision 002: lol runs what the model says; a sandbox is the user's choice).
   - Release signing and how `install.sh` verifies it.
4. **Release notes.** `ci/release-notes.sh` groups commits by type and puts a "Breaking" section first. The v1 notes list everything since v0.1.0.
5. **`docs/guide/upgrading.md`.** Covers 0.1 to 1.0: what changed, the new tool params, failover words, the v1 promise. `scripts/lib/guide.test.ts` passes.
6. **Readiness gate.** Check each item off by evidence in `status.yml`:
   - `heavy bin/check` exits 0, and every `bin/ci` leg passes.
   - `bench/run.sh` on musl: every metric within budget, or named in § Limits with a number.
   - `bin/soak --steps 2000` with the hive: flat.
   - `bin/mem` on an e2e: no leak.
   - M7 results committed. lol is at least level with Claude Code on the 20 tasks, and the big-task track passes.
   - `00-thesis.md` § Limits holds only what v1 knowingly ships with. Each item is a deliberate choice or carries a number.
   - No "planned (plan 2026/12/18/101)" marker is left in `docs/idea/`.
   - A release candidate, `v1.0.0-rc.1`, is tagged and published as a prerelease. On a fresh box:
     - `curl … | sh && lol init && lol -p …` works.
     - `lol update --pre` takes v0.1.3 to the rc.
     - The rc runs the upgrade test against that box's real `lol.db`.
7. **Cut it.**
   - Run the `release` skill: tag `v1.0.0` from green main, watch `release.yml`, verify the assets, the signature and `install.sh`.
   - Update the site changelog.
   - After publication, on a fresh box, `lol update` (without `--pre`) takes v0.1.3 to 1.0.0.
   - Update the status line in `CLAUDE.md`, `README.md` and `docs/idea/README.md`.

## Done when
- The `v1.0.0` release is published with signed static binaries for x86_64 and aarch64.
- `lol update` from v0.1.3 reaches 1.0.0 on a fresh box.
- The upgrade test passes in CI.
