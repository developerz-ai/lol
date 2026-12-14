---
name: release
description: "Use when cutting a lol release: tag from green main, watch release.yml, verify assets, signature and install.sh."
---

# Cut a release

1. `git fetch origin main && sha=$(git rev-parse origin/main)`. That exact SHA must be green: `gh run list --commit "$sha" --workflow ci.yml --json conclusion --jq '.[0].conclusion'` prints `success`. `docs/idea/13-roadmap.md` and README are true for what ships.
2. Version: SemVer, `vX.Y.Z`. Never re-tag a published version.
3. Tag that SHA, not a moving ref: `git tag -a vX.Y.Z -m "lol vX.Y.Z" "$sha" && git push origin vX.Y.Z`
4. Watch the run for this tag by ID (a bare `gh run watch` prompts): `for i in $(seq 30); do id=$(gh run list --workflow release.yml --branch vX.Y.Z --json databaseId --jq '.[0].databaseId'); [ -n "$id" ] && break; sleep 10; done; [ -n "$id" ] || { echo "no release run for vX.Y.Z" >&2; exit 1; }; gh run watch "$id" --exit-status` (the run appears a few seconds after the push, so poll, bounded). Red → fix on main, then tag the next patch.
5. Verify, never pipe an unverified script into a shell: `gh release view vX.Y.Z` lists both arches plus `SHA256SUMS` and its signature. Download `install.sh` from the release and check it against the signed `SHA256SUMS` (signature verified with the committed public key) before running it on a clean box. Then `lol -v`. Updater: on the first release that ships `lol update`, `lol update` must report it is already the latest; on every later release, install the previous release first and prove `lol update` moves it to this one (`lol -v` before and after).
6. The release notes say what changed for a user, in plain words.
