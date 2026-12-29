---
name: release
description: "Use when cutting a lol release or candidate, or when release.yml is red: the changelog, the tag from green main, the watch, the checks, the numbers after it."
---

# Cut a release

1. **In the last PR** (a commit after it is a new SHA to grade): README, the status line of `CLAUDE.md`, `docs/guide/` and `docs/idea/13-roadmap.md` are true for what ships; the landing's run is recorded again (`bun site/record.ts --lol <binary>`, look at the page, commit `site/run.json` and the pictures it wrote); `docs/changelog/<version>.md` says what changes for a user of the last release: `git mv` `next.md` to it where there is one, then the title, the day of the release and the text: a break first, as `**Breaking:** …` with its reason ([decision 014](../../../docs/decisions/014-v1-stability.md); the preflight refuses a tag that buries one), then what matters most (`git log --oneline <last tag>..` shows what is missing), and its line on top of `CHANGELOG.md`. That file becomes the release notes and the site's changelog (`scripts/lib/changelog.test.ts` holds file and line together).
2. **Version.** SemVer: `vX.Y.Z`, or `vX.Y.Z-rc.N` for a candidate (a pre-release; `lol update --pre` takes it). Breaking anything [decision 014](../../../docs/decisions/014-v1-stability.md) promises needs a major version. Never tag a published version again: the next patch.
3. **Tag the SHA, not a moving ref, and grade it before the push:**
   ```bash
   export GITHUB_REPOSITORY=developerz-ai/lol
   git fetch origin main --tags && git tag -a vX.Y.Z -m "lol vX.Y.Z" "$(git rev-parse origin/main)" &&
     sh ci/release-preflight.sh vX.Y.Z &&   # says what is missing (a changelog file too), and the command that waits for it
     sh ci/release-notes.sh vX.Y.Z          # docs/changelog/X.Y.Z.md of that commit, as the release shows it
   ```
   Only after `release-preflight: vX.Y.Z ok` and notes that read well, by itself:
   ```bash
   git push origin vX.Y.Z
   ```
   A fetch with `pruneTags` deletes a tag that is not pushed yet: tag after it. The preflight wants a version above every published one, a candidate's too, `ci.yml` green on that SHA and main's own release build of it done: the tag's build takes its objects (2 to 4 minutes instead of 8). A candidate has the file of its version. `git tag -d vX.Y.Z` undoes a tag that was not pushed.
   One tag at a time: a second one's run waits (`pending`) until the first one's has ended, and its preflight then grades it against what is out. GitHub lets one run wait: a third tag cancels the run of the second. Then, when the others have ended, `gh run rerun "$id"` for the cancelled one; a version below one that is out by then is refused, so tag the next.
4. **Watch without a polling loop:** find the run with a bounded retry of a minute (`gh run list --workflow release.yml --branch vX.Y.Z --json databaseId --jq '.[0].databaseId'`), then `gh run watch "$id" --interval 60 --exit-status`. The jobs: `preflight` → `build`, `build-macos` → `bench` (the budgets) beside `sign` → `old-update` (the latest release's own `lol update` takes this one) → `publish` (released, not yet the latest) → `verify`, `verify-macos` (install.sh and `lol update`, four distros per arch and two Macs) → `major` (moves the branch `v1`, then makes the release the latest; not for a candidate).
5. **Red:** `gh run view "$id" --log-failed`. A registry, a runner or the network → `gh run rerun "$id" --failed`: each job can run again, also after `publish`. A real fault → fix it on main through a PR and tag the next patch (or rc). When nothing was published, that PR also gives the failed version's changelog file and index line the new number (`git mv`), and the failed tag goes (`git push origin --delete vX.Y.Z`, `git tag -d vX.Y.Z`): the site takes a tag for a release. Red after `publish`: by default nobody is given it, `install.sh` and `lol update` still answer with the release before. Who asks can fetch it: an install pinned to it (`LOL_VERSION=vX.Y.Z`) and `lol update --pre`. So a bad build needs its next version soon. Never `--force` a move of `v1`, never a tag `v1` ([decision 023](../../../docs/decisions/023-github-action.md)).
6. **Green, look once yourself:** `gh release view vX.Y.Z` lists three `.gz`, three `.tar.gz`, `install.sh`, `SHA256SUMS`, `.sig` and `.sshsig`; `gh release list -L 1` says `Latest`; `git ls-remote origin refs/heads/v1 'refs/tags/vX.Y.Z^{}'` prints one commit twice; `lol update` in a lol of the last release reaches this one (`--pre` for a candidate). Notes that read badly: mend the file in a PR, which mends the site, and `gh release edit vX.Y.Z --notes-file <f>`.
7. **The numbers follow, in a small PR:** `bench/from-release.sh vX.Y.Z` writes the run's measurements to `bench/baseline.json` and `bench/history.json`; the README's five numbers, version, date and run link change with them (`bun test site` holds them equal). Its table beside Claude Code and Codex: `bench/beside.py --lol <the release's binary>` with their newest versions, on an idle Linux machine, and the versions and the date with it.
