# `.claude/`: AI tooling for working ON lol

This repository is built by agents. This directory is their toolbox. It is not lol's product content: the built-in prompts and skills that ship inside the binary live in `prompts/` and `skills/`.

| Path | Holds | Triggered by |
|---|---|---|
| `commands/` | `/feature` (idea → merged PR), `/planx` (plan under `docs/plans/`) | the user typing `/name` |
| `agents/` | one specialist per module (build-and-ci, net-http-sse, provider-dialects, tools-and-processes, store-sqlite, agent-loop, ui-terminal, release-and-update, cli-arg-parsing, prompt-skill-curation, site-pages), plus `cpp-reviewer` (read-only) and `memory-hunter` | delegation by area: hand an agent the slice whose files it owns |
| `skills/` | verify-change, new-module, fakes-and-fixtures, add-tool, memory-debugging, release | the description matching the task |
| `worktrees/` | a second branch in flight (gitignored) | `git worktree add .claude/worktrees/<slug>` |

Rules: `CLAUDE.md` wins. A skill is the "how", and a rule that repeats in two skills moves to `CLAUDE.md`. Correct a definition in place when the code moves.
