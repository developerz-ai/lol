import { afterEach, expect, mock, test } from 'bun:test';
import { browserHub } from './hub';

const real = globalThis.fetch;
afterEach(() => {
  globalThis.fetch = real;
});

test('each question is one action of the hub, with what it needs', async () => {
  const relay = { id: 'r1', name: 'home', address: 'https://home.example.com' };
  const access = { token: 't', expiresAt: 5, notify: 'n' };
  const answers: Readonly<Record<string, unknown>> = {
    start: { me: { uid: 'gh:1', login: 'ada', name: 'Ada', avatar: null }, relays: [relay] },
    token: access,
    add: { relay, access },
  };
  const asked: [string, unknown][] = [];
  globalThis.fetch = mock(async (url: string | URL | Request, init?: RequestInit) => {
    const path = String(url);
    asked.push([path, JSON.parse(String(init?.body ?? '{}'))]);
    const name = Object.keys(answers).find((each) => path.includes(each));
    return Response.json(name === undefined ? relay : answers[name]);
  }) as unknown as typeof fetch;

  const hub = browserHub();
  expect((await hub.start()).relays).toEqual([relay]);
  expect(await hub.access('r1')).toEqual(access);
  expect((await hub.add({ address: relay.address })).relay).toEqual(relay);
  await hub.add({ address: relay.address, name: 'home' });
  await hub.rename('r1', 'house');
  await hub.remove('r1');
  expect(asked.map(([, body]) => body)).toEqual([
    {},
    { relay: 'r1' },
    { address: relay.address },
    { address: relay.address, name: 'home' },
    { id: 'r1', name: 'house' },
    { id: 'r1' },
  ]);
  expect(new Set(asked.map(([path]) => path)).size).toBe(5);
});
