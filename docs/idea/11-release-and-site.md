# 11 — Release, update, site

## Releases
- Tag `vX.Y.Z` on `main` → `.github/workflows/release.yml` builds the matrix, attaches `lol-<os>-<arch>.gz` (the bare binary: what `install.sh` and `lol update` fetch, no tar parser needed) + `lol-<os>-<arch>.tar.gz` (binary, LICENSE, README) + `SHA256SUMS` + `SHA256SUMS.sig` (Ed25519, key in `src/lol/update/pubkey.hpp` and `install.sh`) + `install.sh`, a build-provenance attestation, and notes from conventional commits (`ci/release-notes.sh`). A tag with a `-` (`v0.2.0-rc.1`) is a pre-release. Before publishing, the previous full release's own binary runs its own `lol update` against a fake GitHub (`scripts/old-update.ts`) on each arch, once per gzip level: the release ships the first level both arches take, and none taken stops the run (lol 0.1.0 refuses some streams `gzip -9` writes). After publishing, CI runs `install.sh` + `lol update` on Alpine, Debian 12, Ubuntu 24.04 and Fedora, on both arches, and updates the previous full release to this one, then "up to date". Every image is pulled from Docker Hub, with retries and two mirrors as fallback (`ci/pull-image.sh`); the build image is pinned by digest. A PR (or push to `main`) that touches what goes into the binary (sources, prompts, skills, dependencies, build files) or its size budget runs the build matrix alone, as version `0.0.0-ci.N`: nothing is signed or published.
- Matrix: `linux-x86_64`, `linux-aarch64`, fully static musl ([12-architecture.md](12-architecture.md)). **Linux first**: macOS arm64 comes after v1 ([decision 005](../decisions/005-linux-first.md)).
- Install: `curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh` → `~/.local/bin/lol` (adds it to PATH via the shell rc if missing), then runs `lol init` when on a terminal (`/dev/tty`: under `curl | sh` stdin is the pipe). It verifies the signature, which needs OpenSSL 3: without it, it installs nothing and prints the package manager's install command (1.1.1 and LibreSSL have no command that checks Ed25519 over a file). `LOL_SKIP_SIGNATURE=1` is the way out where OpenSSL 3 cannot be had: SHA-256 only, with a warning. Then the SHA-256, then runs `lol --version` before installing. `LOL_VERSION=v0.2.0` pins a tag. AUR / deb later.

## `lol update`
1. `GET https://api.github.com/repos/developerz-ai/lol/releases/latest` (or `--pre`: the newest of `/releases`, pre-releases included). `GITHUB_TOKEN` is sent to the API only.
2. Same or older version → "up to date", exit 0. A package-managed path (`/usr/bin`, `/nix/store`, snap, Homebrew) → "update lol with <manager>"; an unwritable dir → `fix: sudo lol update`.
3. Download `SHA256SUMS` + `.sig` and verify the Ed25519 signature against the compiled-in key, then the `.gz` for this os/arch against the signed sum; decompress (CRC and size checked against the gzip trailer, which the inflater may read into) next to the binary as `.lol.update.<pid>`, fsync, and smoke-test `--version`.
4. `rename(.lol.update.<pid>, lol)` (atomic on the same fs) + fsync the dir; print old → new + the release notes' first lines. Any failure leaves the old binary and no temp file.
- Passive check once a day (timestamp in `lol.db kv`), one dim line in the REPL banner: `lol 0.4.0 available · lol update`. Never auto-installs. Off with `LOL_NO_UPDATE_CHECK=1`.

## Site — GitHub Pages, a Bun script
- `site/build.ts` renders static HTML to `site/dist/`, deployed to GitHub Pages by `.github/workflows/pages.yml` on every push to `main` touching `site/`, `docs/guide/`, `docs/idea/`, `install.sh` or `README.md`, and on every published release. Not Ultimate: its static export can't serve under `/lol/` ([decision 006](../decisions/006-site-generator.md)).
- Pages: landing (what, status line from `README.md`, install line; a demo cast once the agent runs), guide (`docs/guide/*.md`, in the order its README links them) and design docs (`docs/idea/*.md`), rendered from the repo, so the docs are the single source, `install.sh`, changelog from releases.
- URL: `https://developerz-ai.github.io/lol/` (repo homepage). Custom domain later.
- Build-time only: no server, no analytics.

## Limits
No demo cast until the agent runs: the landing shows the status line design as a labelled preview, never a fake recording.
