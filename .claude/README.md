# `.claude/`: AI tooling for working ON lol

This repository is built by agents. This directory is their toolbox. It is not lol's product content: the built-in prompts and skills that ship inside the binary live in `prompts/` and `skills/`.

| Path | Holds | Triggered by |
|---|---|---|
| `commands/` | `/feature` (idea → merged PR), `/planx` (plan under `docs/plans/`) | the user typing `/name` |
| `agents/` | one specialist per area (agent-loop, app-wiring, build-and-ci, cli-arg-parsing, config-and-proc, net-http-sse, perf, prompt-skill-curation, provider-dialects, release-and-update, site-pages, store-sqlite, tools-and-processes, ui-terminal), plus `cpp-reviewer` (read-only) and `memory-hunter` | delegation by area: hand an agent the slice whose files it owns |
| `skills/` | verify-change, new-module, fakes-and-fixtures, add-tool, memory-debugging, perf-budgets, evals-and-ab, release | the description matching the task |
| `worktrees/` | a second branch in flight (gitignored) | `git worktree add .claude/worktrees/<slug>` |

## The loop, in scripts
The logic is Bun TypeScript in `scripts/` (tests beside each module); `bin/*` are the entry points.

| When | Run |
|---|---|
| a session starts | `bin/state`: main, the nightly, PRs with their verdict, issues, release, production, tests red now and then |
| a build fails for no reason in the diff | `bin/doctor` (`--prune` drops worktrees whose PR merged, old run logs and unused caches) |
| while editing | `bin/test --changed` (or `bin/test -L <module>`); a seat in a shared checkout: `bin/check --syntax <its files>` |
| before pushing | `bin/check <paths you touched>` (79 = pass), `bin/revert-guard` |
| after pushing | `bin/pr-wait <pr>`: one call, no polling loop; it prints the verdict and the command that goes on |
| CI is red | `bin/ci-failures <pr>` (or `--run <id>`): each job's cause; `bin/ci <leg>` repeats the leg |
| review threads | `bin/pr-threads <pr> --split owners.json`, then the `bin/pr-reply` line it prints; `bin/pr-resolve <pr>` for those answered already |
| it is green | `bin/pr-merge <pr>`, never a raw `gh pr merge` |
| PRs in flight that depend on each other | `bin/integrate <branches>` before merging any |

`bin/pr-wait`, `bin/pr-reply`, `bin/pr-resolve` and `bin/pr-merge` speak the vocabulary of lol's own forge tools (`pr_status`, `pr_wait`, `pr_threads`, `pr_reply`, `pr_merge`; docs/idea/15-contracts.md § 3b), so an agent working on lol and lol itself read a PR the same way.

Rules: `CLAUDE.md` wins. A skill is the "how", and a rule that repeats in two skills moves to `CLAUDE.md`. Correct a definition in place when the code moves: `scripts/lib/claude_dir.test.ts` finds a path or a script that is gone. The `## Identity` of the agents is one text in each file, and the test holds them equal: a preloaded skill would say it once for Claude Code, but lol reads these files too and does not know that field.
