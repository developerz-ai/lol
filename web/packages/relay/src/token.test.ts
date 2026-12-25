import { expect, test } from 'bun:test';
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
