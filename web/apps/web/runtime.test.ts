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
