import { expect, test } from 'bun:test';
import type { Push } from '@web/protocol';
import { Store } from '../store/store';
import { caught } from '../testing/caught';
import { ProviderDesk } from './desk';

const ORIGIN = 'https://router.example.com';

const make = () => {
  const store = Store.open(':memory:', 'a secret that is long enough for this');
  store.join(
    { uid: 'gh:1', login: 'ann', name: 'Ann', avatar: null },
    { publicKey: 'p', fingerprint: 'f', source: 'made', privateKey: 's' },
    0,
  );
  const mine = store.of('gh:1');
  const world = {
    clock: 1_000_000,
    down: false,
    models: ['m1'],
    token: { access_token: 'mar_live_12345' } as object,
    pushes: [] as Push[],
    changed: 0,
    asked: 0,
    /** Lists being read, and the most there were at once. */
    reading: 0,
    peak: 0,
    logs: [] as string[],
  };
  let release = () => {};
  const approved = new Promise<void>((resolve) => {
    release = resolve;
  });
  const desk = new ProviderDesk({
    store: mine,
    push: (_key, push) => world.pushes.push(push),
    changed: () => {
      world.changed += 1;
    },
    now: () => world.clock,
    sleep: async () => approved,
    version: '1',
    device: 'd',
    dial: async (host) => host,
    log: (line) => world.logs.push(line),
    fetch: async (url, init) => {
      if (url.includes('/.well-known/')) {
        const origin = new URL(url).origin;
        return Response.json({
          grant_types_supported: ['urn:ietf:params:oauth:grant-type:device_code'],
          device_authorization_endpoint: `${origin}/device`,
          token_endpoint: `${origin}/token`,
        });
      }
      if (url.endsWith('/device')) {
        return Response.json({
          device_code: 'd',
          user_code: 'C',
          verification_uri: `${ORIGIN}/a`,
          expires_in: 60,
        });
      }
      if (url.endsWith('/token')) {
        return Response.json(world.token, { status: 'access_token' in world.token ? 200 : 400 });
      }
      world.asked += 1;
      world.reading += 1;
      world.peak = Math.max(world.peak, world.reading);
      await Bun.sleep(0);
      world.reading -= 1;
      if (world.down) return new Response(null, { status: 500 });
      if (JSON.stringify(init.headers).includes('wrong'))
        return new Response(null, { status: 401 });
      return Response.json({ data: world.models.map((id) => ({ id })) });
    },
  });
  return { desk, mine, world, release };
};

/** For what must not happen. What must is waited for, however long a busy machine takes. */
const settle = () => Bun.sleep(5);
const until = async (check: () => boolean): Promise<void> => {
  while (!check()) await Bun.sleep(1);
};

test('what does not work is not stored', async () => {
  const { desk, mine, world } = make();
  const url = 'https://a.example.com';
  const code = async (input: object) =>
    (await caught(() => desk.set({ name: 'a', url, ...input }))).code;
  expect(await code({ key: 'wrong' })).toBe('key_refused');
  expect(await code({ name: 'a b' })).toBe('invalid');
  expect(await code({ url: 'http://a.example.com' })).toBe('invalid');
  expect(await code({ key: 'two words' })).toBe('invalid');
  expect(await code({ key: '!cat /etc/passwd' })).toBe('invalid');
  expect(await code({ key: '$HOME' })).toBe('invalid');
  expect(mine.providers()).toEqual([]);
  expect(world.changed).toBe(0);
});

test('a provider is stored, shown without its key, and written on the boxes', async () => {
  const { desk, mine, world } = make();
  const shown = await desk.set({
    name: 'a',
    url: 'a.example.com',
    key: ' key-1234 ',
    sort: 'price',
  });
  expect(shown).toEqual({
    name: 'a',
    url: 'https://a.example.com',
    key: '1234',
    sort: null, // not OpenRouter: it has no hosts to pick from
    models: 1,
    addedAt: 1_000_000,
  });
  expect(world.pushes).toEqual([{ t: 'provider', provider: shown }]);
  expect(world.changed).toBe(1);
  expect(mine.providers()[0]?.key).toBe('key-1234');

  const or = { name: 'or', url: 'https://openrouter.ai/api/v1', key: 'k-1' };
  expect((await desk.set({ ...or, sort: 'latency' })).sort).toBe('latency');
  expect((await desk.set({ name: 'or', url: or.url })).sort).toBe('latency');
  expect(mine.providers()[1]?.key).toBe('k-1');

  // The key of one host is never sent to another, only because the name stayed.
  await desk.set({ name: 'a', url: 'https://b.example.com' });
  expect(mine.providers()[0]).toMatchObject({ url: 'https://b.example.com', key: null });
  await desk.set({ name: 'a', url: 'https://b.example.com', key: '' });
  expect(mine.providers()[0]?.key).toBeNull();
  desk.remove('a');
  expect(world.pushes.at(-1)).toEqual({ t: 'provider.gone', name: 'a' });
  expect((await caught(() => desk.remove('a'))).code).toBe('not_found');
});

test('a member has a bounded number of them', async () => {
  const { desk, mine } = make();
  const row = { url: 'https://a.example.com', key: null, sort: null, models: 0, addedAt: 0 };
  for (let n = 0; n < 50; n += 1) mine.saveProvider({ ...row, name: `p${n}` });
  const url = 'https://b.example.com';
  expect((await caught(() => desk.set({ name: 'x', url }))).code).toBe('too_many');
  expect((await caught(() => desk.connect({ url }))).code).toBe('too_many');
  await desk.set({ name: 'p1', url });
});

test('what is asked for at once is read two at a time, and stays within every bound', async () => {
  const { desk, mine, world } = make();
  world.models = Array.from({ length: 4_000 }, (_, n) => `m${n}`);
  const set = (n: number) => desk.set({ name: `p${n}`, url: 'https://a.example.com' });
  const all = await Promise.allSettled(Array.from({ length: 60 }, (_, n) => set(n)));
  expect(world.peak).toBe(2);
  expect(all.filter(({ status }) => status === 'fulfilled')).toHaveLength(50);
  expect(mine.providers()).toHaveLength(50);
  expect(mine.providers()[49]?.models).toBe(4_000);
  expect(await desk.models()).toHaveLength(10_000);
});

test('pages that come at once wait for the same lists, and a member who left for none', async () => {
  const { desk, world } = make();
  for (const name of ['a', 'b', 'c']) await desk.set({ name, url: 'https://a.example.com' });
  world.clock += 60 * 60_000;
  world.asked = 0;
  await Promise.all(Array.from({ length: 10 }, () => desk.models()));
  expect(world.asked).toBe(3);
  const list = await desk.models();
  expect(await desk.models()).toBe(list); // megabytes at worst, and one for all pages
  desk.remove('b');
  expect((await desk.models()).map(({ ref }) => ref)).toEqual(['a/m1', 'c/m1']);
  await desk.set({ name: 'b', url: 'https://a.example.com' });
  expect(await desk.models()).toHaveLength(3);
  world.asked = 0;

  const late = ['d', 'e', 'f'].map((name) =>
    caught(() => desk.set({ name, url: 'https://a.example.com' })),
  );
  desk.close();
  expect((await Promise.all(late)).map(({ code }) => code)).toEqual(Array(3).fill('not_member'));
  expect(world.asked).toBeLessThan(3);
  expect(desk.list()).toHaveLength(3);
});

test('the lists are asked for again after an hour, and a change is told', async () => {
  const { desk, world } = make();
  await desk.set({ name: 'a', url: 'https://a.example.com', key: 'k-1' });
  expect(await desk.models()).toEqual([{ ref: 'a/m1', name: 'm1' }]);
  expect(world.asked).toBe(1);
  world.pushes.length = 0;
  world.clock += 60 * 60_000;
  world.down = true;
  expect(await desk.models()).toEqual([{ ref: 'a/m1', name: 'm1' }]); // the old list still serves
  expect(world.pushes).toMatchObject([
    { t: 'provider', provider: { name: 'a', models: 1, why: { code: 'unreachable' } } },
  ]);
  expect(desk.list()[0]?.why?.code).toBe('unreachable');
  world.clock += 60 * 60_000;
  await desk.refresh();
  expect(world.pushes).toHaveLength(1); // the same news is no news
  world.clock += 60 * 60_000;
  world.down = false;
  world.models = ['m1', 'm2'];
  await desk.refresh();
  expect(world.pushes.at(-1)).toMatchObject({ provider: { models: 2 } });
  expect(desk.list()[0]?.why).toBeUndefined();
});

test('a check that comes back after the provider changed says nothing', async () => {
  const { desk, mine, world } = make();
  await desk.set({ name: 'a', url: 'https://a.example.com', key: 'k-1' });
  world.clock += 60 * 60_000;
  world.models = ['m1', 'm2'];
  const checking = desk.refresh();
  desk.remove('a');
  await checking;
  expect(mine.providers()).toEqual([]);
  expect(world.pushes.at(-1)?.t).toBe('provider.gone');
});

test('a sign-in ends in a provider, named after its host', async () => {
  const { desk, mine, world, release } = make();
  const started = await desk.connect({ url: 'router.example.com' });
  expect(started).toEqual({ url: `${ORIGIN}/a`, code: 'C', expiresAt: 1_060_000 });
  expect(mine.providers()).toEqual([]);
  release();
  await until(() => world.pushes.length > 0);
  expect(mine.providers()[0]).toMatchObject({ name: 'router', url: ORIGIN, key: 'mar_live_12345' });
  expect(world.pushes).toMatchObject([{ t: 'provider', provider: { name: 'router' } }]);

  // Again: the same provider gets the new key, whatever path it is stored with.
  world.token = { access_token: 'mar_live_67890' };
  await desk.connect({ url: ORIGIN });
  await until(() => mine.providers()[0]?.key !== 'mar_live_12345');
  expect(mine.providers().map(({ key }) => key)).toEqual(['mar_live_67890']);
});

test('a sign-in that fails is told under the address as it was typed', async () => {
  const { desk, mine, world, release } = make();
  world.token = { error: 'access_denied' };
  await desk.connect({ url: 'router.example.com/', name: 'work.router' });
  release();
  await until(() => world.pushes.length > 0);
  expect(world.pushes).toMatchObject([
    { t: 'provider.failed', url: 'router.example.com/', why: { code: 'sign_in_denied' } },
  ]);
  expect(mine.providers()).toEqual([]);
});

test('a key is never replaced by one of another server; too many sign-ins wait their turn', async () => {
  const { desk, world, release } = make();
  await desk.set({ name: 'work.router', url: 'https://a.example.com', key: 'k-1' });
  const taken = () => desk.connect({ url: ORIGIN, name: 'work.router' });
  expect((await caught(taken)).code).toBe('exists');
  for (let n = 0; n < 5; n += 1) await desk.connect({ url: `https://r${n}.example.com` });
  expect((await caught(() => desk.connect({ url: ORIGIN }))).code).toBe('too_many');
  await desk.connect({ url: 'https://r0.example.com' }); // takes the place of the first
  world.pushes.length = 0;
  desk.close();
  release();
  await settle();
  expect(world.pushes).toEqual([]);
});
