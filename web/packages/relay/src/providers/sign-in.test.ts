import { expect, test } from 'bun:test';
import { caught } from '../testing/caught';
import { type SignInParts, signIn } from './sign-in';

const ORIGIN = 'https://router.example.com';
const META = {
  grant_types_supported: ['urn:ietf:params:oauth:grant-type:device_code'],
  device_authorization_endpoint: `${ORIGIN}/device`,
  token_endpoint: `${ORIGIN}/token`,
};
const START = {
  device_code: 'dev-1',
  user_code: 'ABCD-EFGH',
  verification_uri: `${ORIGIN}/activate`,
  verification_uri_complete: `${ORIGIN}/activate?code=ABCD-EFGH`,
  expires_in: 600,
  interval: 2,
};

interface Router {
  readonly meta?: object | Response;
  readonly start?: object | Response;
  readonly tokens?: readonly (object | Response | 'lost')[];
}

const json = (value: object | Response, status = 200) =>
  value instanceof Response ? value : Response.json(value, { status });

const make = ({ meta = META, start = START, tokens = [] }: Router = {}) => {
  const clock = { now: 0 };
  const slept: number[] = [];
  const forms: Record<string, string>[] = [];
  let polls = 0;
  const parts: SignInParts = {
    dial: async (host) => host,
    now: () => clock.now,
    sleep: async (millis) => {
      slept.push(millis);
      clock.now += millis;
    },
    version: '1.0',
    device: 'relay.example.com',
    fetch: async (url, init) => {
      if (init.body !== undefined) {
        forms.push(Object.fromEntries(new URLSearchParams(String(init.body))));
      }
      if (url.endsWith('/oauth-authorization-server')) return json(meta);
      if (url.endsWith('/device')) return json(start);
      const token = tokens[polls] ?? { error: 'authorization_pending' };
      polls += 1;
      if (token === 'lost') throw new TypeError('ECONNRESET');
      return json(token, 'access_token' in token ? 200 : 400);
    },
  };
  const abort = new AbortController();
  const begin = () => signIn(parts, new URL(ORIGIN), 'work', abort.signal);
  const key = async () => (await begin()).key;
  return { begin, key, abort, slept, forms };
};

test('a server without the sign-in, or with it elsewhere, is told as such', async () => {
  const none = [new Response(null, { status: 404 }), new Response('<html>'), {}];
  const partial = { ...META, token_endpoint: '' };
  for (const meta of [...none, partial]) {
    expect((await caught(make({ meta }).begin)).code).toBe('no_sign_in');
  }
  const elsewhere = { ...META, token_endpoint: 'https://evil.example.com/token' };
  expect(await caught(make({ meta: elsewhere }).begin)).toMatchObject({
    code: 'no_sign_in',
    fix: "If that is the router's own address, enter https://evil.example.com.",
  });
  const broken = await caught(make({ meta: { ...META, token_endpoint: 'nowhere' } }).begin);
  expect(broken.fix).toBeUndefined();
  const restarting = make({ meta: new Response(null, { status: 502 }) });
  expect((await caught(restarting.begin)).message).toContain('it answers 502');
});

test('an answer that cannot be trusted is not shown', async () => {
  for (const start of [
    { ...START, device_code: '' },
    { ...START, expires_in: 0 },
    { ...START, user_code: 'two words' },
    { ...START, user_code: '\u001b[2J' },
    { ...START, verification_uri_complete: 'http://router.example.com/x' },
    { ...START, verification_uri_complete: 'https://bank.example.com@evil.example.com/' },
    { ...START, verification_uri_complete: 'javascript:alert(1)' },
    Response.json({ error_description: 'closed\u001b today' }, { status: 403 }),
  ]) {
    expect((await caught(make({ start }).begin)).code).toBe('sign_in_failed');
  }
});

test('waits as the server asks, through lost connections, until it is approved', async () => {
  const pending = { error: 'authorization_pending' };
  const busy = new Response(null, { status: 503 });
  const world = make({
    tokens: [pending, 'lost', busy, { error: 'slow_down' }, { access_token: 'mar_live_12345' }],
  });
  const started = await world.begin();
  expect(started).toMatchObject({
    url: `${ORIGIN}/activate?code=ABCD-EFGH`,
    code: 'ABCD-EFGH',
    expiresAt: 600_000,
  });
  expect(await started.key).toBe('mar_live_12345');
  expect(world.slept).toEqual([2_000, 2_000, 2_000, 2_000, 7_000]);
  expect(world.forms[0]).toEqual({
    client_id: 'lol',
    client_name: 'lol relay 1.0',
    device_name: 'relay.example.com',
    profile: 'work',
  });
  expect(world.forms[1]).toEqual({
    grant_type: 'urn:ietf:params:oauth:grant-type:device_code',
    device_code: 'dev-1',
    client_id: 'lol',
  });
});

test('ends when it is denied, too late, wrong, or not wanted any more', async () => {
  const ends = async (router: Router) => (await caught(make(router).key)).code;
  expect(await ends({ tokens: [{ error: 'access_denied' }] })).toBe('sign_in_denied');
  expect(await ends({ tokens: [{ error: 'expired_token' }] })).toBe('sign_in_expired');
  expect(await ends({ start: { ...START, expires_in: 5, interval: 0 } })).toBe('sign_in_expired');
  expect(await ends({ tokens: [{ error: 'invalid_client' }] })).toBe('sign_in_failed');
  expect(await ends({ tokens: [{ access_token: '!rm -rf /' }] })).toBe('sign_in_failed');
  const left = make();
  left.abort.abort();
  expect((await caught(left.key)).message).toContain('aborted');
});
