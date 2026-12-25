import { afterEach, expect, test } from 'bun:test';
import type { PushSubscriptionLike } from '@ultimat3/pwa/client';
import { devicePush, type PushPage, pushPage } from './device-push';

type Permission = 'default' | 'denied' | 'granted';

const setup = (
  over: {
    readonly permission?: Permission;
    /** What the person answers to the browser's question. */
    readonly answer?: Permission;
    readonly held?: boolean;
    readonly page?: Partial<PushPage>;
  } = {},
) => {
  const did: unknown[] = [];
  const subscription: PushSubscriptionLike = {
    endpoint: 'https://push.example.com/1',
    toJSON: () => ({ keys: { p256dh: 'p', auth: 'a' } }),
    unsubscribe: async () => {
      held = false;
      return true;
    },
  };
  let held = over.held === true;
  const registration = {
    pushManager: {
      getSubscription: async () => (held ? subscription : null),
      subscribe: async () => {
        held = true;
        return subscription;
      },
    },
  };
  const page: PushPage = {
    host: {
      serviceWorker: { ready: Promise.resolve(registration) },
      notification: {
        permission: over.permission ?? 'default',
        requestPermission: async () => over.answer ?? 'granted',
      },
      pushKey: 'AAAA',
      locale: 'en',
      timeZone: 'UTC',
    },
    userAgent: 'Mozilla/5.0 (X11; Linux x86_64)',
    standalone: false,
    registration: async () => registration,
    save: async (input) => did.push(['save', input.endpoint]),
    remove: async (input) => did.push(['remove', input.endpoint]),
    ...over.page,
  };
  return { push: devicePush(page), page, did };
};

const NAMES = ['navigator', 'matchMedia', 'fetch'] as const;
const own = NAMES.map((name) => [name, Object.getOwnPropertyDescriptor(globalThis, name)] as const);
afterEach(() => {
  for (const [name, was] of own) {
    if (was === undefined) Reflect.deleteProperty(globalThis, name);
    else Object.defineProperty(globalThis, name, was);
  }
});

const nothing = { serviceWorker: undefined, notification: undefined } as const;
const PHONE = 'Mozilla/5.0 (iPhone; CPU iPhone OS 19_0 like Mac OS X)';

test('a browser without notifications says so, an iPhone says how to get them', async () => {
  const { page } = setup();
  const host = { ...page.host, ...nothing };
  expect(await setup({ page: { host } }).push.state()).toBe('none');
  expect(await setup({ page: { host, userAgent: PHONE } }).push.state()).toBe('home-screen');
  const opened = { host, userAgent: PHONE, standalone: true };
  expect(await setup({ page: opened }).push.state()).toBe('none');
  expect(await setup({ page: { host } }).push.on()).toBe('none');
});

test('somebody who said no is not asked again', async () => {
  expect(await setup({ permission: 'denied' }).push.state()).toBe('denied');
  expect(await setup({ answer: 'denied' }).push.on()).toBe('denied');
});

test('without a worker, or with a hub that does not answer, it failed', async () => {
  expect(await setup({ page: { registration: async () => undefined } }).push.on()).toBe('failed');
  const refuses = async () => {
    throw new TypeError('no way to the hub');
  };
  expect(await setup({ page: { save: refuses } }).push.on()).toBe('failed');
  const on = setup({ permission: 'granted', held: true, page: { remove: refuses } });
  expect(await on.push.off()).toBe('failed');
  // Told to the hub first: this device is still on.
  expect(await on.push.state()).toBe('on');
});

test('on and off again, each told to the hub', async () => {
  const { push, did } = setup({ permission: 'granted' });
  expect(await push.state()).toBe('off');
  expect(await push.on()).toBe('on');
  expect(await push.state()).toBe('on');
  expect(await push.off()).toBe('off');
  expect(await push.state()).toBe('off');
  expect(did).toEqual([
    ['save', 'https://push.example.com/1'],
    ['remove', 'https://push.example.com/1'],
  ]);
  expect(await setup().push.state()).toBe('off');
});

test('the page itself: its worker, how it was opened, and the hub it tells', async () => {
  const asked: string[] = [];
  const worker = { pushManager: {} };
  const fakes: Record<(typeof NAMES)[number], unknown> = {
    navigator: { userAgent: PHONE, serviceWorker: { getRegistration: async () => worker } },
    matchMedia: (query: string) => ({ matches: query === '(display-mode: standalone)' }),
    fetch: async (input: RequestInfo | URL) => {
      asked.push(String(input instanceof Request ? input.url : input));
      return Response.json(null);
    },
  };
  for (const name of NAMES) {
    Object.defineProperty(globalThis, name, { value: fakes[name], configurable: true });
  }
  const page = pushPage();
  expect([page.userAgent, page.standalone]).toEqual([PHONE, true]);
  expect(await page.registration()).toBe(worker as never);
  const keys = { p256dh: 'p', auth: 'a' };
  const more = { expirationTime: null, locale: 'en', timeZone: 'UTC' };
  await page.save({ endpoint: 'https://push.example.com/1', keys, ...more });
  await page.remove({ endpoint: 'https://push.example.com/1' });
  expect(asked).toHaveLength(2);
  expect(asked[0]).not.toBe(asked[1]);
});
