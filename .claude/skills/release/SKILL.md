---
name: release
description: "Use when cutting a lol release: tag from green main, watch release.yml, verify assets, signature and install.sh."
---

# Cut a release

1. `git fetch origin main && sha=$(git rev-parse origin/main)`. That exact SHA must be green: `gh run list --commit "$sha" --workflow ci.yml --json conclusion --jq '.[0].conclusion'` prints `success` (CI's legs are `bin/check` split by stage; `bin/ci <leg>` reproduces a red one locally). `docs/idea/13-roadmap.md` and README are true for what ships.
2. Version: SemVer, `vX.Y.Z`. Never re-tag a published version.
3. Tag that SHA, not a moving ref: `git tag -a vX.Y.Z -m "lol vX.Y.Z" "$sha" && git push origin vX.Y.Z`
4. Watch the run for this tag without a polling loop: the release run appears a few seconds after the push, so find it once with a bounded retry (`gh run list --workflow release.yml --branch vX.Y.Z --json databaseId --jq '.[0].databaseId'`, at most a minute), then `gh run watch "$id" --exit-status` sleeps until it ends. Red → read the failed job's error lines (`gh run view "$id" --log-failed`), fix on main through a PR (`bin/check`, `bin/pr-wait`), then tag the next patch.
5. Verify, never pipe an unverified script into a shell: `gh release view vX.Y.Z` lists both arches plus `SHA256SUMS` and its signature. Download `install.sh` from the release and check it against the signed `SHA256SUMS` (signature verified with the committed public key) before running it on a clean box. Then `lol -v`. Updater: on the first release that ships `lol update`, `lol update` must report it is already the latest; on every later release, install the previous release first and prove `lol update` moves it to this one (`lol -v` before and after).
6. The release notes say what changed for a user, in plain words.
