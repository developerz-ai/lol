# docker

| File | Is |
|---|---|
| `Dockerfile` | the hub, `ghcr.io/developerz-ai/lol-web` |
| `relay.Dockerfile` | the relay, `ghcr.io/developerz-ai/lol-relay`: [packages/relay/README.md](../packages/relay/README.md) |
| `docker-compose.test.yml`, `test-services.env` | the Postgres that the tests run against |

`.github/workflows/web-images.yml` at the repository's root builds both images, starts them and
pushes them. By hand, from `web/`:

```sh
docker buildx build -f docker/Dockerfile --build-arg BUILD_ID=$(git rev-parse HEAD) --load -t lol-web:try .
```

Each image says what it holds of others in `/THIRD-PARTY-NOTICES`: the licence texts of the npm
packages, of Bun, and in the relay's of the modules Caddy is made of. `notices.ts` makes it in the
build, from the packages themselves; one without a text ends the build.

## Running the hub

One image, two roles. `ROLE=migrate` applies the migrations that are missing and exits; it goes first
at every release, and running it twice does no harm. `ROLE=web` serves. There is no worker, no
scheduler, no Redis and no NATS: two replicas share a Postgres 18 and nothing else.

**Going back to an image from before a migration**: start it with `ROLE=web` alone. Its `ROLE=migrate`
ends with 1 on tables it does not know (`X_DB_DRIFT`, `As of Ultimate 33.5`) and changes nothing. The
web role does not mind what a migration added; where one took something away, only a newer image helps.

It runs as user 1000 with a read-only root. `/tmp` and `/app/.x` are writable mounts, and nothing in
them has to survive. `/healthz` says that it is alive, `/readyz` that it may have traffic; the second
says 503 from SIGTERM on. Metrics are on `METRICS_PORT`, for inside the cluster only.

Each answer to either asks Postgres `select 1`, on `METRICS_PORT` as well, at most once a second.
Without visitors that is nearly all the hub asks: a probe every 5 s is 17,280 statements a day for each
pod. On Kubernetes, which takes a pod it ends out of the balancer by itself, these are enough, 4,320 a
day:

| Probe | Path | Every | Fails after |
|---|---|---|---|
| startup | `/readyz` | 2 s | 30 times |
| readiness | `/readyz` | 30 s | 2 times |
| liveness | `/healthz` | 60 s | 3 times |

The price: a pod that hangs gets requests for up to a minute.

**While Postgres is away both pods stay in**, `health.readiness` in `app.config.ts`. It is away for
both, so the balancer would have none left, and `/`, `/deck` and the keys that every relay asks for
need no database. What needs one answers with an error meanwhile. Watch `/readyz?deep=1`: it says 503
as long as Postgres does not answer.

It calls `github.com`, `api.github.com` and the push services of the browsers; with hCaptcha's keys
`api.hcaptcha.com` as well, and `js.hcaptcha.com` when a browser says that it could not load that.

| Key | Secret | Value |
|---|---|---|
| `DATABASE_URL` | yes | `postgres://user:password@host/name` |
| `APP_URL` | | `https://lol.developerz.ai` |
| `GITHUB_CLIENT_ID` | | of the GitHub App |
| `GITHUB_CLIENT_SECRET` | yes | of the GitHub App |
| `SESSION_SECRET` | yes | `openssl rand -hex 32` |
| `ULTIMATE_CURSOR_SECRET` | yes | `openssl rand -hex 32` |
| `HCAPTCHA_SITE_KEY` | | of hCaptcha: whoever signs in shows first that they are a person. Not set, like the next: nobody is asked |
| `HCAPTCHA_SECRET` | yes | of the same hCaptcha account |
| `HUB_SIGNING_KEY` | yes | `openssl genpkey -algorithm ed25519 -outform DER \| base64 -w0` |
| `HUB_SIGNING_KEY_OTHER` | yes | only while the key is changed, see below |
| `ULTIMATE_VAPID_PUBLIC_KEY` | | `bunx x vapid create` prints both |
| `ULTIMATE_VAPID_PRIVATE_KEY` | yes | a new pair makes every device ask again |
| `ULTIMATE_ENV` | | `production` |
| `ROLE`, `PORT`, `METRICS_PORT` | | `web`, `3000`, `9090` |
| `TRUSTED_PROXY_HOPS` | | how many proxies stand in front: rate limits count by address |

A web role that lacks one of them does not start and names what is missing; `HUB_SIGNING_KEY_OTHER`, the
last three rows and hCaptcha's two together may lack. One that cannot be right (a secret that is too short, an
address without https, the key of `x dev`, one of hCaptcha's two) is refused as well.

**hCaptcha** keeps robots off the sign-in and nobody else. At hCaptcha the site key needs the host of
`APP_URL`. When it cannot be reached, or does not take the keys, people sign in without it and the log
says so once a minute: `hub.captcha.away` as a warning, `hub.captcha.keys_refused` as an error, which
is for whoever set the keys. To try it under `x dev`, put hCaptcha's published test pair into
`.env.development.local`.

**The GitHub App** has the callback `<APP_URL>/auth/sso/github/callback`, no permission and no webhook.
People are known by GitHub's number for them, so nobody's mail address is asked for.

**A new signing key**, without signing anybody out: put it in `HUB_SIGNING_KEY_OTHER` and deploy; swap
the two and deploy; after 90 days, the life of the longest token, take the old one out. If the key
has leaked, take it out at once: every page gets new tokens by itself when it is next opened, and a
relay sends no messages until then. Relays believe the old one for ten minutes more, those that were
not updated since v1.17 for an hour.
