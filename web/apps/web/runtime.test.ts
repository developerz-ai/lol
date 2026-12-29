import { join } from 'node:path';
import { expect, unitTest } from '@ultimat3/testing';
import { runtime } from './runtime';

unitTest('every address other programs rely on is mounted, once', () => {
  const mounted = runtime.routes.map(({ method, path }) => `${method} ${path}`);
  expect(new Set(mounted).size).toBe(mounted.length);
  for (const route of [
    'GET /auth/sso/github',
    'GET /auth/sso/github/callback',
    'POST /auth/sign-out',
    'GET /.well-known/jwks.json',
    'POST /api/notify',
    'GET /relay.sh',
    'GET /join',
  ]) {
    expect(mounted).toContain(route);
  }
});

// Each pod hears only itself: nothing carries an event or an invalidation to the other one. What
// needs that carrier first needs NATS_URL (docs/idea/19-web.md).
unitTest('nothing here waits for word from the other pod', async () => {
  const manifest = await Bun.file(join(import.meta.dir, '../../x.manifest.json')).json();
  expect(manifest.channels).toEqual([]);
  expect(manifest.queries).toEqual([]);
  const renders = manifest.routes.map(({ render }: { render: string }) => render);
  expect(new Set(renders)).toEqual(new Set(['static', 'ssr']));
});

unitTest('without hCaptcha’s keys nothing stands before the sign-in and its page', () => {
  expect(runtime.middleware).toHaveLength(1);
  expect(runtime.routes.map(({ method, path }) => `${method} ${path}`)).not.toContain(
    'POST /auth/sso/github',
  );
});

unitTest('the made-up GitHub is there in development only', () => {
  expect(runtime.routes.map(({ path }) => path).filter((path) => path.startsWith('/_dev'))).toEqual(
    [],
  );
});
