# 023 — A GitHub Action in this repo, started only by people with write access, at a branch `v1`

**Context.** Running lol in CI took 40 lines of YAML: install, `PATH`, git identity, a task that must not be pasted into the shell, exit codes. Everybody who copied them owned their mistakes. The mistake that matters is who may start it: lol has no sandbox and no permission system ([002](002-yolo-only.md)), an issue's text is written by strangers, and the job holds a token.

**Decision.** `action.yml` in the root of this repo wraps `lol -p --json`; its logic is `ci/action.sh`. No new flag, command or config key.

- **Three inputs, each something lol has**: `task` (the prompt), `max-cost` (`--max-cost`, 5 USD unless set: nobody watches the run), `model` (`-m`). Keys and `GH_TOKEN` come through `env`, by the names lol reads everywhere else.
- **Without `task`, the issue that got the label `lol` is the task**, and hears back: a pull request, or a comment with what lol needs. Then the label goes, and putting it back is "go on". The label is the only trigger. A comment that starts a run would bring the issue's text of *that* moment with it: a stranger could ask for something harmless, wait for lol's question, edit the issue, and let the maintainer's answer start the rest.
- **Who commented and may write is asked one by one, side by side.** GraphQL answers for all in one request, but was seen to leave out, for an app's token, somebody who may write, and a maintainer's answer that lol never gets is worse than ten small requests.
- **The action itself asks GitHub whether the person behind the event can write to the repo**, and does not leave it to an `if:` that gets lost in copying. A label is no proof: triage may set one, and an issue form sets one on a stranger's own issue. Events that take write access anyway (`push`, `workflow_dispatch`, `schedule`, …) pass. `pull_request` is none of them: a branch here took write access, but not who labels its pull request, edits it, or opens another from it. Only an app passes there, as an admin installed it and GitHub knows it as no collaborator. No answer from GitHub is a no.
- **The text is the event's**, so an edit after the label is not in it, plus the comments of people who can write and lol's own questions. It goes to lol on stdin, as material; the instruction is ours. Nobody else's words are in it. lol is told not to read the issue again, and to go on only with a pull request from a branch in this repository: anybody can open one from a fork that says it closes the issue. Since v1.11 the `gh` that lol finds first refuses to read that issue (`ci/action.sh`, `guard_gh`), as lol's tools and its shell both go through it. It goes by the number alone, as a repository has many names, so an issue of the same number in another repository is refused too. That stops a slip; a fetch of the issue's page, or a call with another program, is not stopped: the gate is who starts it.
- **`pull_request_target` is an error, and a pull request from a fork starts nothing**, nor does a comment on one, whoever writes it. All of them run what a stranger wrote with this repository's secrets, and a fork's branch can change right after a maintainer's comment.
- **lol does not merge a labelled issue's pull request.** The text was a stranger's; a person looks at what became of it. The same `gh` refuses `pr merge`, a merge by `api`, and auto-merge. A `task` of one's own has lol's usual end.
- **The binary is the release at the commit the action was taken from.** `@v1` never installs a 2.0, and a workflow that pins the action by commit pins the binary with it. The ref comes from `github.action_ref` in the step's `env`: on a runner it names this action, by branch and by commit, also after the nested checkout, while the variable `GITHUB_ACTION_REF` is empty there (tried 2026-12-23).
- **The binary is not cached.** `install.sh` checks its signature on every run. In v1.3.0's release run, installing 1.2.1, updating it to 1.3.0 and asking for an update once more took 1.8 to 2.8 s together, on each of eight runners: a cache saves next to nothing, adds a third-party action, and what comes out of it is checked by nobody. Nor is the session kept: a cache of a public repo can be read from a fork's pull request, and lol asks before its first change, so there is little to go on with.

**`v1` is a branch, not a tag.** Tried on scratch repositories:

| After the ref moved | Tag `v1` | Branch `v1` |
|---|---|---|
| `git fetch origin main --tags`, the release skill's first step | exit 1, `would clobber existing tag`, in every clone that has it | exit 0 |
| `git fetch` with `fetch.pruneTags` | exit 1 | exit 0 |
| `git describe --tags --abbrev=0`, and the previous release in `ci/release-notes.sh` | `v1`, when the tag is annotated | the release |
| moving it back by mistake | nothing stops it: each move is a force-push | git refuses |

`uses:` takes either. CMake's version, `install.sh`, `lol update`, the public-tree check and `release.yml`'s own trigger read `vX.Y.Z` tags or GitHub's releases, so neither touches them.

`release.yml`'s last job, `major`, moves it (`ci/release-major.sh`): only after `verify` installed and updated the release on every distro (the same job makes it the latest release), only to the commit that run built, only forward, and never for a pre-release tag.

**Consequences.**
- `.dz/maintainer/maintainer.yml` no longer deletes branches for their age, any of them: the policy knows no exceptions, and 60 days without a release would have taken `v1` away from everybody who uses it. Merged branches still go with their merge; an abandoned one stays until somebody deletes it.
- Whoever can push to this repo can move `v1`. Who does not want to trust that pins a release's commit ([the guide](../guide/ci.md#who-can-start-it)).
- Dependabot offers nobody the step from `@v1` to `@v2`, as it compares tags. 2.0's notes have to say it.
- With the job's own token, GitHub holds back the checks of lol's pull requests until a person approves them. That fits a label's pull request. A run that should fix its checks and merge needs a bot's token.
- `scripts/action.test.ts` runs `action.yml` step by step with a fake lol and a fake `gh`.

2026-12-23
