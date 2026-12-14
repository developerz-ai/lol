# Deployment

> established by the developerz.ai maintainer agent for the maintainers of this repository from what onboarding read and ran in this repo, then owned by
> its maintainers. Correct it in place; setup never overwrites a page that exists.

CI: .github/workflows/ci.yml runs bin/check on Linux with GCC 14 and Clang 19; no git hooks. Docs site: .github/workflows/pages.yml runs `bun test site` and `bun site/build.ts`, then deploys site/dist/ to GitHub Pages on main pushes touching site/, docs/idea/, install.sh or README.md, and on published releases; build from site/build.ts. Release design: tag vx.y.z, static musl binaries for linux-x86_64/aarch64, SHA256SUMS with Ed25519 signatures, install via install.sh, `lol update` from the GitHub releases API (docs/idea/11-release-and-site.md). Release automation and install.sh are not present in M0.
