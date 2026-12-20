---
name: release
description: "Use when cutting a lol release or release candidate: tag from green main, watch release.yml, verify assets, signature, install.sh and the update from the previous release."
---

# Cut a release

`release.yml`'s first job, `preflight` (`ci/release-preflight.sh`), grades steps 1, 2 and 4 again on the pushed tag and stops the run before anything is built; run it yourself first: `GITHUB_REPOSITORY=developerz-ai/lol sh ci/release-preflight.sh vX.Y.Z` after tagging locally.

1. `git fetch origin main --tags && sha=$(git rev-parse origin/main)`. That exact SHA is green: `gh run list --commit "$sha" --workflow ci.yml --json conclusion --jq '.[0].conclusion'` prints `success`. README, `docs/guide/` and `docs/idea/13-roadmap.md` are true for what ships.
2. **Version.** SemVer: `vX.Y.Z`, or `vX.Y.Z-rc.N` for a candidate (published as a pre-release; `lol update --pre` takes it). `sh ci/check-version.sh X.Y.Z` must pass: it is what the build checks, and the tag glob in `release.yml` lets more through. A breaking change to anything [decision 014](../../../docs/decisions/014-v1-stability.md) promises needs a major version. Never re-tag a published version.
3. **Notes preview.** `sh ci/release-notes.sh vX.Y.Z` after tagging locally: commits grouped by type, Breaking first. A release's notes cover everything since the last release, its candidates included.
4. Tag that SHA, not a moving ref: `git tag -a vX.Y.Z -m "lol vX.Y.Z" "$sha" && git push origin vX.Y.Z`.
5. **Watch without a polling loop:** find the run once with a bounded retry (`gh run list --workflow release.yml --branch vX.Y.Z --json databaseId --jq '.[0].databaseId'`, at most a minute), then `gh run watch "$id" --exit-status`. The jobs: `preflight` (the tag: version, annotated, on main, green, unpublished) → `build` (musl, both arches) → `sign` (one signed candidate set per gzip level) → `old-update` (the previous full release's own `lol update` must take a candidate; none taken stops the run before anything is published) → `publish` → `verify` (install.sh and `lol update` on four distros per arch). Red → `gh run view "$id" --log-failed`, fix on main through a PR, tag the next patch (or the next rc).
6. **Verify by hand once:** `gh release view vX.Y.Z` lists both arches, `SHA256SUMS` and `SHA256SUMS.sig`. Never pipe an unverified script into a shell: check `install.sh` against the signed `SHA256SUMS` with the committed public key first. Then `lol -v`, and from the previous release `lol update` (add `--pre` for a candidate) reaches this one.
7. The site's changelog rebuilds from the release (`publish` dispatches `pages.yml`); check it shows.
