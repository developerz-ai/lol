# Data model

> established by the developerz.ai maintainer agent for the maintainers of this repository from what onboarding read and ran in this repo, then owned by
> its maintainers. Correct it in place; setup never overwrites a page that exists.

Spec: docs/idea/07-storage.md and message/tool shapes in docs/idea/15-contracts.md. No project-level database in M0. Planned: ~/.lol/config.toml (providers only, url + key), ~/.lol/lol.db in SQLite WAL with tables sessions, messages, usage, catalog, kv, heavy_slots; migrations via PRAGMA user_version, forward-only on open. Project state lives in the repo's .claude/ (commands, skills, agents, worktrees), scratch in tmp/lol/, plans in docs/plans/. lol never creates .lol/ in a repo (docs/decisions/004-claude-dir-is-home.md). Retention: latest 4 sessions per repo, usage rolled into usage_daily before pruning.
