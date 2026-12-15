# `.claude/`: AI tooling for working ON lol

This repository is built by agents. This directory is their toolbox. It is not lol's product content: the built-in prompts and skills that ship inside the binary live in `prompts/` and `skills/`.

| Path | Holds | Triggered by |
|---|---|---|
| `commands/` | `/feature` (idea → merged PR), `/planx` (plan under `docs/plans/`) | the user typing `/name` |
| `agents/` | one specialist per module (build-and-ci, net-http-sse, provider-dialects, tools-and-processes, store-sqlite, agent-loop, ui-terminal, release-and-update, cli-arg-parsing, prompt-skill-curation, site-pages), plus `cpp-reviewer` (read-only) and `memory-hunter` | delegation by area: hand an agent the slice whose files it owns |
| `skills/` | verify-change, new-module, fakes-and-fixtures, add-tool, memory-debugging, release | the description matching the task |
| `worktrees/` | a second branch in flight (gitignored) | `git worktree add .claude/worktrees/<slug>` |

## The loop, in scripts
| When | Run |
|---|---|
| a session starts, or a build fails for no reason in the diff | `bin/doctor` (`--prune` drops worktrees whose PR merged) |
| while editing | `bin/test --changed` (or `bin/test -R <name>`) |
| before pushing | `bin/check <paths you touched>` (79 = pass) |
| CI red on one leg | `heavy bin/ci <leg>` reproduces it exactly; the job's last lines list every failing file |
| after pushing | `bin/pr-wait <pr>`: one call, no `until gh pr checks; sleep` loops; 0 merge-ready, 1 red (fix and push), 2 timeout (call again) |
| several PRs in flight that depend on each other | `heavy bin/integrate` (or `bin/integrate <branches>`) before merging any |

Rules: `CLAUDE.md` wins. A skill is the "how", and a rule that repeats in two skills moves to `CLAUDE.md`. Correct a definition in place when the code moves.
