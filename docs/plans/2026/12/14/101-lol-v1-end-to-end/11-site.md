# 11 — Site (GitHub Pages, Ultimate)

> Part of [overview.md](overview.md). Depends on: 09 for content; scaffold can start any time.

## Files to change (all new)
- `site/` — an app built with the Ultimate framework (`../ultimate`, `bunx create-ultimate`), statically rendered.
- `.github/workflows/pages.yml` — build `site/` + copy `install.sh` → deploy to Pages on push to main touching `site/**`, `docs/idea/**`, `install.sh`.

## Steps
1. **Check first**: does Ultimate render a fully static build (no server) suitable for Pages? Read `../ultimate` docs/wiki for static/SSG export. Yes → continue. No → `site/build.ts` (≤ 150 lines, Bun) rendering `docs/idea/*.md` + a landing page to `site/dist/`; record the choice in `docs/decisions/005-site-generator.md`.
2. Pages: landing (what, demo cast, install line), docs rendered from `docs/idea/` (single source), changelog from releases, `/install.sh`.
3. Enable Pages (`gh api -X POST repos/developerz-ai/lol/pages -f build_type=workflow`).

## Done when
`https://developerz-ai.github.io/lol/` serves the landing + docs; `/install.sh` downloads; Lighthouse ≥ 95 on the landing.
