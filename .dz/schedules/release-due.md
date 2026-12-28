# Weekly brief: release-due

Every Thursday. Decide whether main deserves a release, and if so cut it. `release.manager` stays `none` in `maintainer.yml`: this brief is the release manager, and it follows the `release` skill (`.claude/skills/release/SKILL.md`) step by step.

## Rows

- `release-needed`: since the last release main holds a user-visible `feat` or `fix` in `src/`, `prompts/` or `skills/`, its head is green and the docs are true for it: a patch or minor tag is pushed.
- `release-blocked`: a release is due but main is red or a doc is false for what ships: no tag, the reason is reported.

## Decide
1. `git fetch origin --tags`; the last release is the newest tag without a `-` (`git describe --tags --abbrev=0 --exclude '*-*' origin/main`).
2. List what changed since: `git log <last tag>..origin/main`, and what users are told of it, `docs/changelog/next.md`. A release needs that file as `docs/changelog/<version>.md` with its line in `CHANGELOG.md`, on main: without them it is `release-blocked`, and a pull request that renames it is what is asked for.
3. Release only when there is a user-visible change: a `feat` or `fix` in `src/`, `prompts/` or `skills/`. CI, docs and tooling alone are not a release.
4. The version: a patch for fixes only; a minor when there is a `feat`; a major never from this brief (a breaking change to what decision 014 promises needs a human).
5. Main's head must be green on `ci.yml`, and `docs/idea/00-thesis.md` § Limits, README and `docs/guide/` true for what ships. Otherwise: no release, and say why.

## May change
- Push one annotated tag `vX.Y.Z` on main's green head, then watch `release.yml` to the end (`gh run watch`, no polling loop).
- Never: re-tag or delete a published version, a major version, a pre-release, edits to `release.yml` or the signing setup, a commit to main.

## Spend cap
$0: no paid eval or provider call. The release run itself uses CI minutes only.

## Report
The last release, the commits counted user-visible (or "none: no release"), the tag pushed, the release run's link and verdict, and the `verify` job's result on every distro.
