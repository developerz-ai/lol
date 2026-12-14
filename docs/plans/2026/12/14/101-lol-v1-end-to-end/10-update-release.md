# 10 — Update and release

> Part of [overview.md](overview.md). Depends on: 09.

## Files to change (all new)
- `src/lol/update/self_update.{hpp,cpp}` — research `cpp-stack.md` § 7 exactly: releases API, `.gz` asset, Ed25519-signed `SHA256SUMS` (public key compiled in), same-dir temp + `--version` smoke + atomic rename, package-manager path refusal, daily passive check.
- `.github/workflows/release.yml` — research § 9 release workflow (Alpine musl x86_64 + arm64 native runners, sign sums with `LOL_RELEASE_SIGNING_KEY` secret, attestations, release notes from conventional commits).
- `ci/build-musl.sh` — research § 9.
- `install.sh` — Linux only (clear message elsewhere); runs `lol init` at the end when on a TTY; detect arch, download `.gz` + sums + sig, verify with `openssl pkeyutl` when present (else sha256 only, says so), install to `~/.local/bin/lol`.

## Steps
1. Generate the Ed25519 keypair once (owner's box), store the private key as the repo secret `LOL_RELEASE_SIGNING_KEY`, commit the public key into `src/lol/update/pubkey.hpp`.
2. Update tests against a local test server serving fake releases: up-to-date, newer, bad signature, bad sha, unwritable dir, package-managed path.
3. Tag `v0.1.0-rc1`; verify artifacts on Alpine, Debian 11, Ubuntu 24.04, Fedora (CI container matrix running `lol -v` on each).

## Done when
`v0.1.0` released; `install.sh` + `lol update` verified on fresh x86_64 and aarch64 containers.
