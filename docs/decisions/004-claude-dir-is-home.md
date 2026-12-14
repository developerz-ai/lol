# 004 — `.claude/` is the project dir; `~/.lol/lol.db` is the user state

**Context.** The user's repos already carry `.claude/commands`, `.claude/skills`, `.claude/agents`, `CLAUDE.md`, and a `.claude/worktrees/` convention. A new `.lol/` dir would split them.

**Decision.** lol reads and writes the project's `.claude/` (and reads `.opencode/`, `.codex/`, `AGENTS.md`). User state lives in SQLite at `~/.lol/lol.db`; config in `~/.lol/config.toml`. Scratch goes to `./tmp/lol/` when the repo has `tmp/`.

**Consequences.** Claude Code and lol share every repo with zero migration. lol never adds a dotdir to a repo root.

2026-12-14
