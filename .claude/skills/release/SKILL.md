---
name: release
description: Use when cutting a lol release: tag from green main, watch release.yml, verify assets, signature and install.sh.
---

# Cut a release

1. `main` is green in CI and `docs/idea/13-roadmap.md` / README are true for what ships.
2. Version: SemVer, `vX.Y.Z`. Never re-tag a published version.
3. `git tag -a vX.Y.Z -m "lol vX.Y.Z" origin/main && git push origin vX.Y.Z`
4. `gh run watch` on the release workflow. Red → fix on main, then tag the next patch.
5. Verify: `gh release view vX.Y.Z` lists both arches plus `SHA256SUMS` and its signature; on a clean box, `curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh && lol -v && lol update`.
6. The release notes say what changed for a user, in plain words.
