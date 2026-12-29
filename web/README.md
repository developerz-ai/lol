# lol on the web

Every server you work on, on one page: `lol.developerz.ai`. What it is and why it is built this way:
[docs/idea/19-web.md](../docs/idea/19-web.md); for users:
[docs/guide/web.md](../docs/guide/web.md).

Two programs, built with [Ultimate](https://github.com/developerz-ai/ultimate) on Bun:

- **the hub** (`apps/web`): the page, the sign-in with GitHub, a person's list of relays, the tokens
  that relays accept, messages to devices. It knows no server, no key and no code.
- **the relay** (`packages/relay`): a container that a person runs. SSH to their servers on one side,
  one WebSocket to the page on the other.

## Start

```sh
bun run setup    # packages, the migrations, the manifest
bun run dev      # http://localhost:4300
```

Open `http://localhost:4300` (`localhost`, not `127.0.0.1`: the cookie is bound to it) and press the
button. There is nothing to install and no GitHub App to make: a made-up GitHub signs you in as Ada,
and the database runs inside the process. Both go away when `DATABASE_URL` or `GITHUB_CLIENT_ID` is
set in `.env.development.local`.

A second dev server beside the first needs its own state and port:

```sh
ULTIMATE_STATE_DIR=$PWD/.x/two PORT=4310 METRICS_PORT=4319 bunx x dev --port 4310
```

## Layout

| Path | Holds |
|---|---|
| `apps/web/site` | pages without a sign-in; script only for the button that copies and hCaptcha's check |
| `apps/web/app/deck` | the deck, the one page after the sign-in: what runs in the browser |
| `apps/web/app/{auth,keys,relays,push}` | accounts, the signing keys, the list of relays and their tokens, messages |
| `apps/web/app/pwa`, `app/assets` | what makes the deck open at once, also offline and in the middle of a release |
| `apps/web/test` | what several tests share |
| `packages/protocol` | what page, relay and link say to each other: types, no I/O |
| `packages/relay` | the relay and its installer |
| `packages/db` | the tables and the migrations |
| `packages/i18n` | every word a user reads: `catalogs/en/<part>.json` |
| `docker` | the two images: [docker/README.md](docker/README.md) |

## Check

The gate is `bin/check --only web` at the repository's root. It starts the Postgres for the tests
itself and runs `x verify`; CI runs the same, cut into the `web-*` legs of
`.github/workflows/ci.yml`. While working, in `web/`:

```sh
bun test ./apps/web/app/relays     # one directory; the ./ matters
bunx tsc -p .
bunx x verify --only boundaries    # one step of the gate
```

After a change to a table: `bunx x db gen <name>`, then `bunx x db migrate`. A migration that is
merged is never edited.
