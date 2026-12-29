// The hub as its container runs it, on a Postgres of its own: what it asks the database when nobody
// asks the hub anything. Its own counter says so, the one that METRICS_PORT gives to a scraper.
import { join } from 'node:path';
import { acquireWorkerDatabase, allowHost, expect, liveTest } from '@ultimat3/testing';

/** Sees a poll that costs something. One that waits longer than this is rare, and not seen. */
const WATCHED_MS = 3_000;

const secret = (): string => crypto.randomUUID() + crypto.randomUUID();
const base64 = (bytes: ArrayBuffer): string => Buffer.from(bytes).toString('base64');

function freePort(): number {
  const server = Bun.listen({ hostname: '127.0.0.1', port: 0, socket: { data() {} } });
  server.stop(true);
  return server.port;
}

/** Everything `docker/README.md` asks of the environment, made up on the spot. */
async function settings() {
  const signs = await crypto.subtle.generateKey('Ed25519', true, ['sign', 'verify']);
  const pushes = await crypto.subtle.generateKey({ name: 'ECDSA', namedCurve: 'P-256' }, true, [
    'sign',
    'verify',
  ]);
  const point = Buffer.from(await crypto.subtle.exportKey('raw', pushes.publicKey));
  const { d = '' } = await crypto.subtle.exportKey('jwk', pushes.privateKey);
  return {
    PATH: Bun.env.PATH ?? '',
    NODE_ENV: 'production',
    ULTIMATE_ENV: 'production',
    HOST: '127.0.0.1',
    PORT: String(freePort()),
    METRICS_PORT: String(freePort()),
    BUILD_ID: 'idle',
    APP_URL: 'https://hub.example.com',
    GITHUB_CLIENT_ID: 'nobody',
    GITHUB_CLIENT_SECRET: secret(),
    SESSION_SECRET: secret(),
    ULTIMATE_CURSOR_SECRET: secret(),
    STORAGE_SIGNING_SECRET: secret(),
    HUB_SIGNING_KEY: base64(await crypto.subtle.exportKey('pkcs8', signs.privateKey)),
    ULTIMATE_VAPID_PUBLIC_KEY: point.toString('base64url'),
    ULTIMATE_VAPID_PRIVATE_KEY: d,
  };
}

const run = (env: Record<string, string>) =>
  Bun.spawn(['bun', join(import.meta.dir, 'server.ts')], {
    env,
    stdout: 'ignore',
    stderr: 'pipe',
    // Asked politely it goes on for five seconds, for a balancer to notice.
    killSignal: 'SIGKILL',
  });

liveTest(
  'a hub that nobody visits leaves its database alone, and so does what it answers from memory',
  async () => {
    await using database = await acquireWorkerDatabase();
    const env = { ...(await settings()), DATABASE_URL: database.url };
    expect(await run({ ...env, ROLE: 'migrate' }).exited).toBe(0);
    await using hub = run({ ...env, ROLE: 'web' });
    const [pages, metrics] = [`127.0.0.1:${env.PORT}`, `127.0.0.1:${env.METRICS_PORT}`];
    allowHost(pages);
    allowHost(metrics);
    const isReady = async () =>
      (await fetch(`http://${pages}/readyz`).catch(() => undefined))?.status === 200;
    while (!(await isReady())) {
      expect(hub.exitCode === null ? '' : await new Response(hub.stderr).text()).toBe('');
      await Bun.sleep(100);
    }

    const statements = async (): Promise<number> => {
      const series = await (await fetch(`http://${metrics}/metrics`)).text();
      const counts = series.matchAll(/^db_client_operation_duration_seconds_count\{.*\} (\d+)$/gm);
      return [...counts].reduce((sum, [, n]) => sum + Number(n), 0);
    };
    await Bun.sleep(500); // The last answer to `/readyz` asked the database once more.
    const before = await statements();
    // Its start: a series that has got another name would count nothing, ever.
    expect(before).toBeGreaterThan(0);

    await Bun.sleep(WATCHED_MS);
    expect(await statements()).toBe(before);

    for (const path of ['/.well-known/jwks.json', '/relay.sh', '/join']) {
      const { status } = await fetch(`http://${pages}${path}`, { redirect: 'manual' });
      expect([200, 302]).toContain(status);
      expect([path, await statements()]).toEqual([path, before]);
    }
  },
  { needs: ['postgres'], timeoutMs: 60_000 },
);
