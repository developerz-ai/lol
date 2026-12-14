# 11 — Release, update, site

## Releases
- Tag `vX.Y.Z` on `main` → GitHub Actions builds the matrix, attaches `lol-<os>-<arch>.tar.gz` + `SHA256SUMS`, writes notes from conventional commits.
- Matrix: `linux-x86_64`, `linux-aarch64`, fully static musl ([12-architecture.md](12-architecture.md)). **Linux first**: macOS arm64 comes after v1 ([decision 005](../decisions/005-linux-first.md)).
- Install: `curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh` → `~/.local/bin/lol` (adds it to PATH via the shell rc if missing), then runs `lol init` when stdin is a TTY. AUR / deb later.

## `lol update`
1. `GET https://api.github.com/repos/developerz-ai/lol/releases/latest` (or `--pre`).
2. Same version → "up to date", exit 0.
3. Download the asset for this os/arch + `SHA256SUMS`; verify; extract next to the binary as `lol.new`.
4. `rename(lol.new, lol)` (atomic on the same fs); print old → new + the release notes' first lines.
- Passive check once a day (timestamp in `lol.db kv`), one dim line in the REPL banner: `lol 0.4.0 available · lol update`. Never auto-installs.

## Site — GitHub Pages, a Bun script
- `site/build.ts` renders static HTML to `site/dist/`, deployed to GitHub Pages by `.github/workflows/pages.yml` on every push to `main` touching `site/`, `docs/idea/`, `install.sh` or `README.md`, and on every published release. Not Ultimate: its static export can't serve under `/lol/` ([decision 006](../decisions/006-site-generator.md)).
- Pages: landing (what, status line from `README.md`, install line; a demo cast once the agent runs), docs (rendered from `docs/idea/*.md`, so the docs are the single source), `install.sh`, changelog from releases.
- URL: `https://developerz-ai.github.io/lol/` (repo homepage). Custom domain later.
- Build-time only: no server, no analytics.

## Limits
No demo cast until the agent runs: the landing shows the status line design as a labelled preview, never a fake recording.
