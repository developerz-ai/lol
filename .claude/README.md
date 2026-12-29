# `.claude/`: AI tooling for working ON lol

Not lol's product: the prompts and skills that ship inside the binary are in `prompts/` and `skills/`.

| Path | Holds | Read when |
|---|---|---|
| `commands/` | `/feature` (idea → merged PR, and the rules for several agents in one checkout), `/planx` (a plan under `docs/plans/`) | the user types it |
| `skills/` | verify-change (before every commit, up to the merge), new-module, fakes-and-fixtures, add-tool, memory-debugging, perf-budgets, evals-and-ab, release | the description matches the task |
| `agents/` | the owner of each area: agent-loop, app-wiring, build-and-ci, cli-arg-parsing, config-and-proc, net-http-sse, perf, prompt-skill-curation, provider-dialects, release-and-update, site-pages, store-sqlite, tools-and-processes, ui-terminal, web-and-relay; beside them cpp-reviewer (reads only) and memory-hunter | delegation: hand an agent the slice whose files it owns |
| `worktrees/` | a second branch in flight (gitignored) | `git worktree add .claude/worktrees/<slug>` |

`web/.claude/` is another kit, the framework's, and a session started at the root lists its skills but not its agents: `web-and-relay` leads there.

## Keep it true and short
- `CLAUDE.md` is in every request of every agent here, the descriptions in every session: what a script's `-h` or its output says at the moment it matters does not go there. A rule stands in one place, with its why: all agents need it → `CLAUDE.md`; before a commit → `verify-change`; one area → its agent or skill.
- `scripts/lib/claude_dir.test.ts` finds a path or a script that is gone, an area without an owner and a text over its size; correct a definition in place when the code moves.
- The `## Identity` of the agents is one text in each file, and the test holds them equal: a preloaded skill would say it once for Claude Code, but lol reads these files too and does not know that field.
- `bin/pr-*` speak the vocabulary of lol's own `pr` and `pr_write` tools (`docs/idea/15-contracts.md` § 3b), so an agent working on lol and lol itself read a PR the same way.
- Conventions beyond this repo: developerz-ai's `gold-standards-in-ai`.
