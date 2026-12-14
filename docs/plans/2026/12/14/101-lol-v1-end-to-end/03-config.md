# 03 — Config

> Part of [overview.md](overview.md). Depends on: 01.

## Files to change (all new)
- `src/lol/config/config.{hpp,cpp}` — load `~/.lol/config.toml` (toml++), create with 0600 on first write; schema per `docs/idea/02-providers-and-profiles.md` (default, aliases, profiles.*.providers.*: base_url, key|key_env|key_cmd, dialect, models, compat, headers; models.*: context, price, compat, reasoning; teams.*; heavy; guards; mcp; queue).
- `src/lol/config/refs.{hpp,cpp}` — model ref resolution: alias → `profile/provider/model` → shortest unique suffix → fuzzy (contracts § 5). Pure; takes a catalog snapshot.
- `src/lol/config/env_profile.{hpp,cpp}` — implicit `env` profile from `ANTHROPIC_*`, `OPENAI_*`, `OPENROUTER_API_KEY`.
- `src/lol/config/scrub.{hpp,cpp}` — key scrubber: every resolved key value + common key shapes (`sk-…`, `sk-ant-…`, `mar_live_…`, `ghp_…`, `github_pat_…`, PEM) → `«redacted»`; Aho–Corasick over known values, regex for shapes; used by logs, DB writes, display, `--json`.
- `src/lol/config/watch.{hpp,cpp}` — inotify/kqueue file watcher (debounced) used for live MCP + config reload.
- `src/lol/config/project.{hpp,cpp}` — repo root (git), scratch dir resolution (`tmp/lol` if `tmp/` exists else `$XDG_CACHE_HOME/lol/<hash>`), `.mcp.json` path.

## Steps
1. Parse + validate with positioned errors (`config.toml:12:3: unknown dialect "opnai" — fix: openai-chat`).
2. Refs resolution table tests (exact, alias, suffix, fuzzy "kimi k3 from the router's openrouter", ambiguity rule).
3. `key_cmd` executed once per process, cached in memory, never written anywhere.
4. Scrubber with property test: no configured key value survives any input.

## Tests
`tests/config_parse_test.cpp`, `tests/config_refs_test.cpp`, `tests/config_scrub_test.cpp`, `tests/config_watch_test.cpp`.

## Done when
The README example config loads; every ref form in `02` resolves; scrubber passes; a config edit fires the watcher within 500 ms.
