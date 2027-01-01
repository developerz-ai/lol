// The part of the worker that answers people, over a browser that writes down what it does.
import { expect, test } from 'bun:test';
import { answerPeople, type Told, withPeople } from './worker';

const HERE = 'https://lol.example.com';

interface Window {
  readonly url: string;
  readonly visibilityState?: 'visible' | 'hidden';
  /** Nobody in it hears a message: it is still loading. */
  readonly isDeaf?: boolean;
}

const aWorker = (windows: readonly Window[], start = answerPeople, longest?: number) => {
  const did: string[] = [];
  const told: Told[] = [];
  const heard = new Map<string, (event: never) => void>();
  start(
    {
      addEventListener: (type: string, hear: (event: never) => void) => heard.set(type, hear),
      location: { origin: HERE },
      navigator: {
        setAppBadge: async (count?: number) => {
          did.push(`badge ${count}`);
          throw new DOMException('not installed', 'NotAllowedError');
        },
      },
      clients: {
        matchAll: async (which: object) => {
          expect(which).toEqual({ type: 'window', includeUncontrolled: true });
          return windows.map(({ url, visibilityState = 'hidden', isDeaf = false }) => ({
            url: HERE + url,
            visibilityState,
            focus: async () => did.push(`focus ${url}`),
            navigate: async (to: string) => did.push(`${url} loads ${to}`),
            postMessage: (said: Told, [port]: readonly MessagePort[] = []) => {
              told.push(said);
              if (!isDeaf) port?.postMessage(true);
            },
          }));
        },
        openWindow: async (url: string) => did.push(`open ${url}`),
      },
    } as never,
    '/deck',
    longest,
  );
  const send = async (type: string, event: object): Promise<void> => {
    let work: Promise<unknown> | undefined;
    const waitUntil = (given: Promise<unknown>): void => {
      work = given;
    };
    heard.get(type)?.({ ...event, waitUntil } as never);
    await work;
  };
  const tap = (url: unknown) =>
    send('notificationclick', {
      notification: { data: { url }, close: () => did.push('close') },
      stopImmediatePropagation: () => did.push('mine'),
    });
  return { did, told, tap, push: () => send('push', {}) };
};

test('a tapped message goes on in the deck that is open, wherever that is by now', async () => {
  const windows = [{ url: '/' }, { url: '/deck#/settings' }, { url: '/deck' }];
  const { did, told, tap } = aWorker(windows);
  await tap('/deck#/session/r/s%201');
  expect(told).toEqual([{ go: '#/session/r/s%201' }]);
  expect(did).toEqual(['mine', 'close', 'focus /deck#/settings']);
});

test('a deck that is still loading hears nothing: it is led there by its address', async () => {
  const { did, tap } = aWorker([{ url: '/deck#/settings', isDeaf: true }], answerPeople, 1);
  await tap('/deck#/session/r/s');
  expect(did).toEqual([
    ...['mine', 'close', 'focus /deck#/settings'],
    '/deck#/settings loads /deck#/session/r/s',
  ]);
  // Without a place in it there is nothing to wait for.
  await tap('/deck');
  expect(did.slice(4)).toEqual(['mine', 'close', 'focus /deck#/settings']);
});

test('without one it opens the deck there', async () => {
  const { did, told, tap } = aWorker([{ url: '/sign-in' }]);
  await tap('/deck#/session/r/s');
  expect(did).toEqual(['mine', 'close', 'open /deck#/session/r/s']);
  expect(told).toEqual([]);
});

test('a message leads to a place in the deck, whatever address is in it', async () => {
  const { did, tap } = aWorker([]);
  for (const url of [
    'https://evil.example.com/deck#/a',
    '/auth/sign-out#/a',
    'http://[',
    undefined,
  ]) {
    await tap(url);
  }
  expect(did.filter((each) => each.startsWith('open'))).toEqual(Array(4).fill('open /deck'));
});

test('the icon says that something came while nobody looked, and a page puts its number there', async () => {
  const asleep = aWorker([{ url: '/deck' }, { url: '/' }]);
  // It is refused in a tab, which is no failure of the message.
  await asleep.push();
  expect(asleep.did).toEqual(['badge undefined']);
  expect(asleep.told).toEqual([{ count: true }]);
  const inSight = aWorker([{ url: '/deck', visibilityState: 'visible' }]);
  await inSight.push();
  expect([inSight.did, inSight.told]).toEqual([[], []]);
});

test('as the text it is sent as it needs nothing from this file', async () => {
  const text = withPeople('OF THE FRAMEWORK', '/deck');
  const [own = '', rest] = text.split(';\nOF THE');
  expect(rest).toBe(' FRAMEWORK');
  let scope: unknown;
  const { did, told, tap } = aWorker([{ url: '/deck' }], (given) => {
    scope = given;
    new Function('self', own)(scope);
  });
  await tap('/deck#/session/r/s');
  expect(told).toEqual([{ go: '#/session/r/s' }]);
  expect(did).toEqual(['mine', 'close', 'focus /deck']);
});
