# `.claude/`: AI tooling for working ON lol

This repository is built by agents. This directory is their toolbox. It is not lol's product content: the built-in prompts and skills that ship inside the binary live in `prompts/` and `skills/`.

| Path | Holds | Triggered by |
|---|---|---|
| `commands/` | `/feature` (idea → merged PR), `/planx` (plan under `docs/plans/`) | the user typing `/name` |
| `agents/` | one specialist per area (agent-loop, app-wiring, build-and-ci, cli-arg-parsing, config-and-proc, net-http-sse, perf, prompt-skill-curation, provider-dialects, release-and-update, site-pages, store-sqlite, tools-and-processes, ui-terminal), plus `cpp-reviewer` (read-only) and `memory-hunter` | delegation by area: hand an agent the slice whose files it owns |
| `skills/` | verify-change, new-module, fakes-and-fixtures, add-tool, memory-debugging, perf-budgets, evals-and-ab, release | the description matching the task |
| `settings.json` | the permission allowlist for the repo's own scripts, read-only `gh` and `ctest` | Claude Code, on start |
| `worktrees/` | a second branch in flight (gitignored) | `git worktree add .claude/worktrees/<slug>` |

## The loop, in scripts
The logic is Bun TypeScript in `scripts/` (tests beside each module); `bin/*` are the entry points.

| When | Run |
|---|---|
| a session starts, or a build fails for no reason in the diff | `bin/doctor` (`--prune` drops worktrees whose PR merged, keeping any branch whose commits are nowhere else, old run logs and unused caches) |
| while editing | `bin/test --changed` (or `bin/test -L <module>`) |
| before pushing | `bin/check <paths you touched>` (79 = pass) |
| CI red on one leg | `bin/ci <leg>` reproduces it exactly; the job's last lines list every failing file |
| after pushing | `bin/pr-wait <pr>`: one call, no `until gh pr checks; sleep` loops; prints a `pr_status` verdict (green · pending · failing · infra · threads · unmergeable · stalled) |
| answer review threads | `bin/pr-reply <pr> --file replies.json` (`[{"thread": <id>, "body": "…"}]`): one GraphQL mutation per 10 replies, then one to resolve; backoff on GitHub's secondary rate limit. Never one REST call per reply |
| replied to every review thread | `bin/pr-resolve <pr>` (`--list` shows the open ones), batched the same way |
| before opening the PR | `bin/revert-guard` (also a CI job): fails when the merge would delete lines main added since your branch forked; rebase and keep them, or `revert-ok: <reason>` in a commit message |
| several PRs in flight that depend on each other | `bin/integrate` (or `bin/integrate <branches>`) before merging any |

`bin/pr-wait`, `bin/pr-reply`, `bin/pr-resolve` and `bin/pr-merge` speak the vocabulary of lol's own forge tools (`pr_status`, `pr_wait`, `pr_threads`, `pr_reply`, `pr_merge`; docs/idea/15-contracts.md § 3b), so an agent working on lol and lol itself read a PR the same way.

Rules: `CLAUDE.md` wins. A skill is the "how", and a rule that repeats in two skills moves to `CLAUDE.md`. Correct a definition in place when the code moves.
