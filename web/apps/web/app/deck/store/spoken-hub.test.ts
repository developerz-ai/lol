import { expect, test } from 'bun:test';
import { problemOf } from './error';
import type { Hub } from './hub';
import { spokenHub } from './spoken-hub';

const setup = (code?: string) => {
  let out = 0;
  let network = true;
  const no = async (): Promise<never> => {
    throw Object.assign(new RangeError(`POST /api/tokens/relay: ${code}`), { code });
  };
  const deaf: Hub = { start: no, access: no, add: no, rename: no, remove: no };
  const hub = spokenHub(deaf, {
    words: (said) => ({ code: said, message: `words for ${said}` }),
    online: () => network,
    signedOut: () => {
      out += 1;
    },
  });
  return {
    hub,
    out: () => out,
    unplug: () => {
      network = false;
    },
  };
};

const why = async (asked: Promise<unknown>) =>
  asked.then(
    () => undefined,
    (error: unknown) => problemOf(error),
  );

test('no word of the framework reaches a person, whatever was asked', async () => {
  const { hub, out, unplug } = setup('X_CLIENT_TRANSPORT_FAILED');
  const all = () => [
    hub.start(),
    hub.access('r'),
    hub.add({ address: 'https://relay.example.com' }),
    hub.rename('r', 'home'),
    hub.remove('r'),
  ];
  for (const asked of all()) {
    expect(await why(asked)).toEqual({ code: 'no_hub', message: 'words for no_hub' });
  }
  unplug();
  for (const asked of all()) expect((await why(asked))?.code).toBe('no_network');
  expect(out()).toBe(0);
});

test('signed out or gone, one is sent to sign in', async () => {
  for (const code of ['X_UNAUTHENTICATED', 'X_SESSION_EXPIRED', 'X_LOL_ACCOUNT_GONE']) {
    const { hub, out } = setup(code);
    expect((await why(hub.start()))?.code).toBe('signed_out');
    expect(out()).toBe(1);
  }
});

test('what the hub refuses for a reason keeps its reason', async () => {
  expect((await why(setup('X_LOL_HUB_ADDRESS').hub.start()))?.code).toBe('bad_address');
  expect((await why(setup('X_LOL_HUB_RELAYS_FULL').hub.start()))?.code).toBe('relays_full');
  expect((await why(setup('X_LOL_HUB_RELAY_UNKNOWN').hub.start()))?.code).toBe('relay_unknown');
  expect((await why(setup().hub.start()))?.code).toBe('no_hub');
});

test('an answer goes through as it is', async () => {
  const access = { token: 't', expiresAt: 1, notify: 'n' };
  const hub = spokenHub({ access: async () => access } as unknown as Hub, {
    words: (code) => ({ code, message: '' }),
    online: () => true,
    signedOut: () => undefined,
  });
  expect(await hub.access('r')).toBe(access);
});
