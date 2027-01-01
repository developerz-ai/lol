import { expect, test } from 'bun:test';
import { allowHost } from '@ultimat3/testing';
import { problemIn } from './problem';
import { HUB, makeHub, RELAY } from './testing/hub';
import { hubVerifier } from './token';

const make = async () => {
  const clock = { now: 1_800_000_000_000 };
  const hub = await makeHub(() => clock.now);
  const verifier = hubVerifier({
    hub: HUB,
    audience: RELAY,
    now: () => clock.now,
    fetch: hub.fetch,
  });
  const why = async (token: string): Promise<string> => {
    try {
      await verifier.verify(token);
      return 'accepted';
    } catch (thrown) {
      expect(problemIn(thrown)?.code).toBe('bad_token');
      return problemIn(thrown)?.message ?? '';
    }
  };
  return { clock, hub, verifier, why };
};

const seconds = (clock: { now: number }, more: number) => Math.floor(clock.now / 1000) + more;

test('refuses what is not a token of this hub for this relay', async () => {
  const { clock, hub, why } = await make();
  for (const text of ['', 'a.b', 'a.b.c', 'a.b.c.d', `${btoa('null')}.x.y`]) {
    expect(await why(text)).toContain('not a token');
  }
  expect(await why(await hub.token({}, { alg: 'none' }))).toContain('signed as the hub signs');
  expect(await why(await hub.token({}, { alg: 'HS256' }))).toContain('signed as the hub signs');
  expect(await why(await hub.token({ iss: 'https://evil.example.com' }))).toContain('another hub');
  expect(await why(await hub.token({ aud: `${RELAY}/` }))).toContain('another address');
  expect(await why(await hub.token({ aud: [RELAY] }))).toContain('another address');
  expect(await why(await hub.token({ exp: seconds(clock, -61) }))).toContain('ran out');
  expect(await why(await hub.token({ exp: 'never' }))).toContain('ran out');
  expect(await why(await hub.token({ sub: '1' }))).toContain('names nobody');
  expect(await why(await hub.token({ login: '' }))).toContain('names nobody');
});

test('refuses a changed body and a signature of somebody else', async () => {
  const { hub, why } = await make();
  const [head, , signature] = (await hub.token()).split('.');
  const [, body] = (await hub.token({ sub: 'gh:2' })).split('.');
  expect(await why(`${head}.${body}.${signature}`)).toContain('signature is wrong');
  const other = await makeHub(() => 1_800_000_000_000);
  expect(await why(await other.token())).toContain('signature is wrong');
});

// Who can make the hub answer with a redirect, or sits in front of it, would say whose keys count.
test('the keys are the ones at the address of the hub: a redirect is not followed', async () => {
  const other = await makeHub(() => Date.now());
  const keys = await (await other.fetch(`${HUB}/.well-known/jwks.json`, {})).text();
  using elsewhere = Bun.serve({ hostname: '127.0.0.1', port: 0, fetch: () => new Response(keys) });
  const to = `http://127.0.0.1:${elsewhere.port}/`;
  using front = Bun.serve({
    hostname: '127.0.0.1',
    port: 0,
    fetch: () => Response.redirect(to, 302),
  });
  const hub = `http://127.0.0.1:${front.port}`;
  for (const { port } of [elsewhere, front]) allowHost(`127.0.0.1:${port}`);
  const verifier = hubVerifier({ hub, audience: RELAY, now: () => Date.now() });
  const answer = verifier.verify(await other.token({ iss: hub })).then(
    () => 'accepted',
    (thrown) => problemIn(thrown)?.message,
  );
  expect(await answer).toContain('hub does not answer');
});

test('says who it is, with a minute for clocks that differ', async () => {
  const { clock, hub, verifier } = await make();
  const exp = seconds(clock, -30);
  const token = await hub.token({ exp, name: '', avatar: 'https://a.example.com/1.png' });
  expect(await verifier.verify(token)).toEqual({
    me: { uid: 'gh:1', login: 'ann', name: 'ann', avatar: 'https://a.example.com/1.png' },
    until: exp * 1000,
  });
});

test('the keys are asked for once, and again for a new one, at most once a minute', async () => {
  const { clock, hub, why } = await make();
  await Promise.all([hub.token(), hub.token()].map(async (token) => why(await token)));
  expect(hub.asked).toBe(1);
  await hub.rotate();
  const fresh = await hub.token();
  expect(await why(fresh)).toContain('key is unknown');
  clock.now += 60_000;
  expect(await why(fresh)).toBe('accepted');
  expect(await why(await hub.token({}, { kid: 'made-up' }))).toContain('key is unknown');
  expect(hub.asked).toBe(2);
});

test('a key that the hub takes back, as it leaked, counts ten minutes more', async () => {
  const { clock, hub, why } = await make();
  const forged = await hub.token({ exp: seconds(clock, 86_400) });
  expect(await why(forged)).toBe('accepted');
  await hub.rotate();
  clock.now += 9 * 60_000;
  expect(await why(forged)).toBe('accepted');
  clock.now += 61_000;
  expect(await why(forged)).toContain('key is unknown');
  expect(hub.asked).toBe(2);
});

test('a hub that was away for a moment is asked again in a moment, and less often the longer it is', async () => {
  const { clock, hub, why } = await make();
  const token = await hub.token();
  hub.down = true;
  const began = clock.now;
  expect(await why(token)).toContain('hub does not answer');
  // Not at once: everybody who is there asks the relay again and again.
  clock.now += 1_000;
  expect(await why(token)).toContain('hub does not answer');
  expect(hub.asked).toBe(1);
  const asked = [0];
  for (let last = 1; clock.now < began + 300_000; clock.now += 1_000) {
    expect(await why(token)).toContain('hub does not answer');
    if (hub.asked > last) asked.push((clock.now - began) / 1000);
    last = hub.asked;
  }
  expect(asked).toEqual([0, 2, 6, 14, 30, 62, 122, 182, 242]);
  hub.down = false;
  clock.now = began + 302_000;
  expect(await why(token)).toBe('accepted');
  // From then on it is as before: the next one waits a moment, not a minute.
  await hub.rotate();
  hub.down = true;
  clock.now += 60_000;
  const next = await hub.token();
  expect(await why(next)).toContain('hub does not answer');
  hub.down = false;
  clock.now += 2_000;
  expect(await why(next)).toBe('accepted');
});

test('a hub that is down stops only who it does not know', async () => {
  const { clock, hub, why } = await make();
  expect(await why(await hub.token())).toBe('accepted');
  hub.down = true;
  clock.now += 2 * 60 * 60_000;
  expect(await why(await hub.token())).toBe('accepted');
  clock.now += 60_000;
  expect(await why(await hub.token({}, { kid: 'k2' }))).toContain('hub does not answer');
  expect(hub.asked).toBe(3);
});
