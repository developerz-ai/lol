# 03 — Config

> Part of [overview.md](overview.md). Depends on: 01.

## Files to change (all new)
- `src/lol/config/config.{hpp,cpp}` — load the optional `~/.lol/config.toml` (toml++): providers only (`[name]` / `[profile.name]` with `url` + `key`, key forms literal / `$ENV` / `!command`), optional `[search]`; anything else is an error naming the line. Created 0600.
- `src/lol/config/refs.{hpp,cpp}` — model name resolution against live catalogs: full ref → shortest unique suffix → fuzzy with provider/profile narrowing (`02` § Naming). Pure; takes a catalog snapshot.
- `src/lol/config/env_profile.{hpp,cpp}` — implicit `env` profile from `ANTHROPIC_*`, `OPENAI_*`, `OPENROUTER_API_KEY`.
- `src/lol/config/scrub.{hpp,cpp}` — key scrubber: every resolved key value + common key shapes (`sk-…`, `sk-ant-…`, `mar_live_…`, `ghp_…`, `github_pat_…`, PEM) → `«redacted»`; Aho–Corasick over known values, regex for shapes; used by logs, DB writes, display, `--json`.
- `src/lol/config/watch.{hpp,cpp}` — inotify/kqueue file watcher (debounced) used for live MCP + config reload.
- `src/lol/config/project.{hpp,cpp}` — repo root (git), scratch dir resolution (`tmp/lol` if `tmp/` exists else `$XDG_CACHE_HOME/lol/<hash>`), `.mcp.json` path.

## Steps
1. Parse + validate with positioned errors (`config.toml:4:1: unknown key "dialect" — only url and key are read`).
2. Name resolution table tests (exact ref, suffix, fuzzy "opus", "glm 5.4 from z.ai", "kimi k3 from the router's openrouter", ties → default profile then newest).
3. `!command` keys run once per process, cached in memory, never written anywhere.
4. Scrubber with property test: no configured key value survives any input.

## Tests
`tests/config_parse_test.cpp`, `tests/config_refs_test.cpp`, `tests/config_scrub_test.cpp`, `tests/config_watch_test.cpp`.

## Done when
The README example config loads; every name form in `02` resolves; scrubber passes; a config edit fires the watcher within 500 ms.
