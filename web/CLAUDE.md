# Web

One file, two names: `AGENTS.md` is a symlink to it.
Facts live in `x.manifest.json`; this file holds only what an agent cannot infer from the code.

Every row below names what refuses it. A rule with nothing in the last column does not exist.

There is no global `x`: every command here is `bunx x …`, the CLI this app installs.

Before stating or working around a framework limit, ask the installed framework:
`bunx x docs "<question>"`, and `bunx x errors explain <CODE>` for an error code.

Before an edit, ask what it reaches: `bunx x impact <file> --json` names the routes, actions,
queries, jobs, MCP tools, published operations and tests it touches, each with provenance.

| Rule | Detail | Refused by |
|---|---|---|
| One gate | `bun run verify` — `bunx x verify`, which builds what its `budgets` step weighs. Green means shippable; never merge red. CI runs the same gate, cut into parts: `bun run verify plan --json` names them, each runner runs `bun run setup && bun run verify --only <steps>`, and `bun run verify merge` is the verdict | the gate itself, and `.github/workflows/ci.yml` on every push and pull request; `.github/workflows/image.yml` publishes only a commit it passed |
| Coverage | the unit suite covers 95% of the lines and functions of this app's own source — every file under `apps/` and `packages/`, one no test loads counted at 0%. A floor, not the goal: a test added to raise it is proven by mutation — break the source, watch it go red, restore | `X_COVERAGE_BELOW_FLOOR` on the `unit` step; `coverage` in `x.verify.json` states the floor, and it only rises |
| Many agents | a worker: `bun test ./<file>`, `bunx x test --filter <path>`; the coordinator: the gate, once | review |
| One way | generators, not hand-rolled files: `bunx x g resource`, `bunx x g action`, `bunx x g route` | review |
| Surfaces | `site/` is 0kb JS and may not import `app/`; `shared/` is a leaf | `X_BOUNDARY_SITE_TO_APP` |
| Data | routes call actions and queries; only `repo.ts` touches the database | `X_BOUNDARY_ROUTE_TO_DB` |
| Repos | a `repo.ts` reads through the typed handle, never a `sql` literal it can express; reported, not refused: an `await` per loop turn outside `expectedQueryLoop('<why>', fn)`, a bare `.all()` (it stops at 50 rows: say `.limit(n)`) | `repo-raw-sql`, `repo-await-in-loop`, `repo-unbounded` |
| Fan-out | a database call per element of a list runs through `mapBounded(rows, fn, { width })` from `@ultimat3/core` — never `Promise.all(rows.map(async …))`, one statement per row at once; a `// why:` on the line admits a list bounded where it is built | `unbounded-fanout` |
| Jobs | a job's `.enqueue()` is awaited, so a refused one is never lost | `unawaited-enqueue` |
| Vendors | a server `fetch(` carries a `signal` in its own options — better, it is `outbound()` from `@ultimat3/core/outbound`: a deadline, the caller's signal, safe-only retry | `raw-fetch` |
| Runtime | every Bun pin — `packageManager`, `.bun-version`, CI's `bun-version:`, the image's `FROM oven/bun:` — names the version `engines.bun` declares, and an image builds on a digest | `runtime-pin` |
| Env | declared in `envSchema` | `undeclared-env` |
| Polling | an island re-reads a query on a timer with `useQuery(ref, input, { poll: pollEvery(ms) })` (`@ultimat3/realtime`), anything else with `visibleInterval(run, ms)` from `@ultimat3/core/page` — no call while the tab is hidden, none after a lost session — never a bare `setInterval(`; a `// why:` on the line admits a tick that is not a read | `raw-interval` |
| Confirmation | a destructive act asks through `ConfirmDialog` from `@ultimat3/ui` — Cancel focused, a native post, stays open on a refusal — never `confirm(`; a `// why:` on the line admits a call that is not that question | `native-confirm` |
| Errors | never `throw new Error` — declare each code once, `defineError({ code, title, status, cause, fix })` from `@ultimat3/core/page`, and throw its class; never a handwritten `UltimateError` subclass | `bare-error`, `error-declared` |
| Money | `{ minor, currency }`, never a float — `money()` on the column | the type: `price: 19.99` is TS2322, `number` is not `MoneyInput` |
| Time | store UTC, format with an explicit IANA time zone | `unzoned-date` |
| Strings | every user-facing string goes through `t()` | `untranslated-string` |
| Colour | semantic tokens only, never a raw hex | `raw-colour` |
| Lengths | a length is a token or `rem()`, never a raw `px` | `raw-length` |
| Breakpoints | a viewport query names a breakpoint rung (`respond-up`, `respond-down`, `respond-between`), never a width | `raw-breakpoint` |
| Layers | a `z-index` is a named layer, never a number | `raw-z-index` |
| Shadows | a shadow comes off the shadow scale, never a hand-written offset and blur | `raw-shadow` |
| Timing | a duration and an easing curve come off the motion scale — `motionTiming()` from `@ultimat3/ui/motion` in TypeScript — never a literal | `raw-motion`, `raw-motion-script` |
| Motion adapter | animation through `@ultimat3/ui/motion` and `@ultimat3/effects`, never an animation or shader library | `motion-adapter` |
| Frame loops | `frameLoop(tick, { el })` from `@ultimat3/ui/motion`, never a bare `requestAnimationFrame(`; a `// why:` admits one | `raw-frame-loop` |
| Effects | a `<canvas>` or WebGL context only inside `EffectCanvas` (`@ultimat3/effects`), whose `fallback` is required | `effect-without-fallback` |
| Classes | a class a component reads off its stylesheet is one that sheet compiles | `undefined-style-class` |
| Native attributes | a native JSX tag spells DOM attributes in lowercase (`minlength`, `tabindex`), never Solid 1's camelCase | `legacy-jsx-attribute` |
| Properties | a custom property a stylesheet reads is one the app declares | `undeclared-custom-property` |
| Interaction | a click is answered by a control — never a `<div onClick>`, and never a `role=` where the native tag exists | `semantic-interactive` |
| Focus | `outline: none` replaces the ring in the same rule or the one beside it, or it does not remove it | `focus-visible` |
| Images | every image carries width + height or an aspect-ratio, and the priority one is never `loading="lazy"` | `image-dimensions` |
| Motion | animate `transform` and `opacity` — never a layout property, never `transition: all`; reorder with `layout()` from `@ultimat3/ui/motion` | `animated-layout-property`, `animated-layout-script` |
| Islands | every `*.island.tsx` has a sibling `*.island.states.ts`, so `bunx x shot --island` can photograph its failures | `island-without-states` |
| Island mounts | a `mount` replaces its server markup through `mountOver`, so a render that throws shows the server's HTML, not a blank box | `island-mount-clears` |
| Image | a file the image ships imports no devDependency, test or dockerignored path; reported | `fixture-in-image`, `image-excluded-import` |
| Links | a literal internal link names a route in `x.manifest.json`; reported | `internal-href` |
| Dialogs | a raw `<dialog>` takes `closedby="any"` (or is `<Dialog>`), its box unpadded; reported | `dialog-light-dismiss` |
| Reduced motion | a moved box, scroll timeline or `@view-transition` sits in `prefers-reduced-motion: no-preference`; reported | `motion-reduced` |
| States | a state that repaints the background restates `color`; reported | `state-colour` |
| Size | one file, one job — 500 lines of reviewable logic, and split past it | `X_FILE_TOO_LONG` |

Each lowercase name is a guard the framework ships, run on `bunx x verify`'s `boundaries` step
from the installed version. `guards/shipped.json` sets one's severity (`"warning"`, `"off"`);
`bunx x g guard <name>` writes this app's own into `guards/`.

The last five rows are about what this app is like to USE, and each is decidable from the file
alone — which is why they are those five and not the many that are not. A role is a promise:
`role="button"` obliges you to answer Space, Enter, focus and disabled, and the native element
already does. Only `transform` and `opacity` animate without a layout pass. An image with no box
moves everything under it when its bytes land.

Size is a hard line and not a style note: past 500 lines a file has stopped being the
unit of review, and `bunx x verify` refuses it. The one exemption is a file that is nothing but re-exports —
it has one job by construction, and its length tracks the API's size rather than its complexity;
one statement of logic in such a file re-arms the ceiling on the same save.

Coverage counts execution, not validation: 100% is reachable with zero assertions, and a covered
branch whose test cannot fail is worse than an uncovered one, because it reads as done. An
`exclude` entry under `coverage` is for code a unit test cannot execute — an island's
browser-only mount, a container entry point — carries its `why`, and is printed by `bunx x doctor`.

Every test the scaffold and the generators write is the idiom to copy. A `*.live.test.ts` runs
on a real Postgres, a `*.e2e.test.ts` in a real browser; the rest on `unit`, in memory.

A suite that needs a real server reads it from `docker/test-services.env`: Postgres 18, Redis, NATS
and S3 from `docker/docker-compose.test.yml`, in RAM, with durability and logging off.
`bun run verify` starts it itself when nothing answers at `TEST_DATABASE_URL` and Docker is
there; by hand it is `docker compose -f docker/docker-compose.test.yml up -d --wait` then
`set -a; . docker/test-services.env; set +a`. A resource a test opens is held with
`await using` — `await using db = await acquireWorkerDatabase()` drops its database however
the test ends:

| What | How its test runs it | Copy from |
|---|---|---|
| a page | `renderRoute(page, { url, actor })` — `load`, `meta` and the page on one resolution; assert on `view.text`, `view.html`, `view.meta`, `view.islands` | `apps/web/app/dashboard/page.test.ts` |
| a component | `renderView(Component, props)` | `apps/web/shared/shell.test.ts` |
| an island | `mountIsland`, once per state its `*.island.states.ts` declares | `apps/web/shared/theme-toggle.island.test.ts` |
| an action or a query | `target.as(actor, input)` — the refusal first, then what it answers | `apps/web/api/health.test.ts` |
| a job, a task, a backfill | `test('…', async ({ runJobs }) => …)` — a worker in this process; assert on `trace.steps` and each run's `outcome` | what `bunx x g job` writes |
| a repo, a seed | as an actor, `runWithContext(ctxOf({ actor }), …)`, with `driver.reset?.()` after each | `packages/db/src/seed.test.ts` |

Money is the one row with no guard, deliberately: a float has no static signature a text rule can
see, and the type already fires — measured, `price: 19.99` in a seed is
`TS2322: Type 'number' is not assignable to type 'MoneyInput'`. A guard that pretended to check
it would be worse than the type that really does.

Commands: `bun run setup`, `bun run dev`, `bun run verify`, `bunx x g <primitive>`,
`bunx x g guard <name>`, `bunx x db branch create <name>`, `bunx x doctor`. `setup` is
`bin/setup.ts`, a file Bun runs, so all three are the same command in PowerShell, cmd and bash.

- `bunx x g --help` lists every generator kind, and is the only place that list is stated.
- Destructive database work goes in a branch, `bunx x db branch create <name>`, never the shared
  dev database.
- `bunx x db gen` also writes `packages/db/schema/`, the whole schema as SQL, one file per
  table: read it, never edit it. `bunx x verify` fails with `X_SCHEMA_DUMP_DRIFT` when it is not
  what the migrations produce, and `bunx x db gen` rewrites it.
- `bunx x doctor` explains a broken environment and prints the fix for every finding.
- `.claude/` holds the agent kit that reads this file: five skills, five boundary-scoped agents.
  Managed: `bunx x kit` rewrites them, an edit in place is `X_KIT_DRIFT`; yours go in `app-*`.

## Visual quality

`apps/web/DESIGN.md` is this app's design — tokens, type, motion, sources — read before rendering.

| Rule | Refused by |
|---|---|
| every colour pair a theme changes meets WCAG 2.2 AA | `defineTheme`: `X_UI_CONTRAST_INSUFFICIENT` |
| motion is optional: loops and effects stop for reduced motion, a hidden tab and `MotionToggle` | `raw-frame-loop`, `motion-adapter` |
| an effect's static frame renders first, so `site/` stays 0kb JS | `effect-without-fallback`, the `budgets` step |
| a look is matched by measurement: `bunx x shot <route> --against .x/design/<slug>` | recorded, never gating |

## Agent tools

| Tool | What it answers | How to reach it |
|---|---|---|
| `x.manifest.json` | every route, action, query, job and policy, generated — read it before searching the tree | `bunx x manifest` rewrites it |
| `bunx x impact <file|primitive> --json` · `bunx x graph --json` | what an edit reaches, and the app as one graph (declared, import and observed edges) | rebuilt on every call |
| `.mcp.json` | the dev tools over MCP: routes, schema, policies, the database, tests, the gate — `bunx x mcp tools` lists them | a client that reads `.mcp.json` starts it; from any other, run `bunx @ultimat3/cli mcp serve --transport stdio` here |
| `POST /mcp` | this app's own tools — every action declaring `mcp: { expose: true }` — for a remote agent | `apps/web/mcp.ts`; under `bun run dev`, `Authorization: Bearer dev-agent.admin`, else an API key |
| `.claude/skills/` | `feature` (hive, one PR, done when merged), `planx`, `verify`, `upgrade`, `design-research` | plain markdown any agent can follow; `bunx x kit` keeps them current |

Project notes for web:

- Production rows: read `lol` through the db gateway first (read-only, audited). In lol, Claude Code and other MCP clients: the `db-gateway` server of the repository's `.mcp.json` (set `DB_GATEWAY_URL`; the first call opens SSO). In a developerz.ai run: the `db_*` tools (`db_list_servers` shows the gateway and server names, then `db_query`); `db-gateway` does not answer there. Name the columns: `SELECT *` is refused. Direct database access is the fallback while it is down, read only.
