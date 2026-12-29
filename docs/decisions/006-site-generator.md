# 006 — The site is a Bun script, not an Ultimate app

**Context.** [11](../idea/11-release-and-site.md) planned the Pages site as an Ultimate app rendered to static HTML. Checked 2026-12-14 against Ultimate 32.0.0: `x build --target static` does emit static HTML, but (1) every URL it writes is root-absolute (`/styles/…`, `/sw.js` with scope `/`), and its `basePath` exists only for server mounts, so the export breaks under a Pages project path (`/lol/`) without a custom domain; (2) the scaffold is ~200 files plus 236 MB of `node_modules` (Postgres, auth, jobs, admin, MCP) to publish markdown; (3) a static build took 3.5 minutes and does not render `docs/idea/*.md` out of the box.

**Decision.** `site/build.ts` (Bun, no dependencies: `Bun.markdown` renders the docs) writes `site/dist/`: landing, `docs/idea/*.md` as pages, a changelog from `docs/changelog/`, `install.sh` copied from the repo root. Every link is relative, so the output works at `/lol/` and on a custom domain alike. `.github/workflows/pages.yml` tests, builds and deploys it.

**Consequences.** One file to read, a sub-second build, nothing to install in CI but Bun. No islands or PWA: the site needs neither. If lol ever moves to a custom domain and wants interactive pages, revisit Ultimate then.

2026-12-14
