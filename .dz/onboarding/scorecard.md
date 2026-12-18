# AI-first scorecard

> This card is the repository's own — established by the developerz.ai maintainer agent for the maintainers of this repository; each onboarding run rewrites the file whole, the latest run wins, and the same card is stored on the platform.

- Run: `run_a5b26757a86644c1a01c848efb7dcd03`
- Computed: 2026-12-14T21:30:18.451Z
- Proof: **unprovable** — `bin/check` did not run green at head on this box. Nothing in the repository’s own code was changed to force it; the excerpt below is the record.
- Score: 11 of 15 items ok

## `policy` — ok

- .dz/maintainer/maintainer.yml already present, left alone
- .dz/maintainer/reviewer.md already present, left alone

## `brain` — ok

- CLAUDE.md already present, left alone

## `roster` — ok

- .claude/agents/cli-arg-parsing.md established
- .claude/agents/prompt-skill-curation.md established
- .claude/agents/site-pages.md established

## `skills` — ok

- .claude/skills/verify-change/SKILL.md established

## `scripts` — ok

- bin/setup already present, left alone
- bin/dev already present, left alone
- bin/check already present, left alone
- bin/stop established, then removed (v1): bin/dev runs in the foreground, so a session leaves nothing to stop
- ./bin/setup exited 0 at head (0.0s)

## `wiring` — ok

- .mcp.json already present, left alone

## `commands` — ok

- .claude/commands already present, left alone

## `access` — gap

- landed 2 of 4 asked: SENTRY_ACCESS_TOKEN, SENTRY_HOST
- still missing: ZAI_API_KEY, GITHUB_TOKEN

## `layout` — gap

- partial house layout
- no apps/ or packages/ at the repository root

## `smoke_test` — unprovable

- tests/cli_test.cpp in the repository
- ./bin/check at head: red, exit 1 (16.3s)

## `env_example` — ok

- .env.example established

## `agents_md` — ok

- AGENTS.md already present, left alone

## `per_workspace_brains` — ok

- single-package repository: 0 workspaces
- CLAUDE.md already present, left alone

## `docs_readme` — ok

- docs/README.md already present, left alone

## `gate_proved` — unprovable

- ./bin/check at head: red, exit 1 (16.3s)
