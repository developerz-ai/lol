import { afterEach, describe, expect, test } from 'bun:test';
import { join } from 'node:path';
import { browserHost } from './browser';
import { problemOf } from './error';

const HERE = join(import.meta.dir, '..');

/** The word alone, which asks nobody: these letters in this file, and no others. */
const ONLY_THE_WORD: Readonly<Record<string, string>> = {
  // The method pdf.js calls; what it answers is a part of the page.
  [join('files', 'look', 'pdf', 'extras.ts')]: 'fetch({ filename }: {',
  // The event of a service worker.
  [join('files', 'look', 'play', 'worker.ts')]: "'fetch'",
};

describe('the one file that speaks to another origin', () => {
  test('no other file of the deck names a way out of the page, in any spelling', async () => {
    const ways = /\b(?:WebSocket|fetch|XMLHttpRequest|EventSource|sendBeacon)\b/;
    const found: string[] = [];
    for await (const file of new Bun.Glob('**/*.{ts,tsx}').scan({ cwd: HERE })) {
      if (/\.test\.ts$/.test(file) || file === join('store', 'browser.ts')) continue;
      const code = (await Bun.file(join(HERE, file)).text())
        .replaceAll(/\/\*[\s\S]*?\*\//g, '')
        .replaceAll(/(?<!:)\/\/.*$/gm, '')
        .replaceAll(ONLY_THE_WORD[file] ?? /$^/g, '');
      if (ways.test(code)) found.push(file);
    }
    expect(found).toEqual([]);
  });
});

describe('the browser', () => {
  const undo: (() => void)[] = [];
  afterEach(() => {
    for (const each of undo.splice(0)) each();
  });
  const put = (name: string, value: unknown): void => {
    const was = Object.getOwnPropertyDescriptor(globalThis, name);
    undo.push(() => {
      if (was === undefined) Reflect.deleteProperty(globalThis, name);
      else Object.defineProperty(globalThis, name, was);
    });
    Object.defineProperty(globalThis, name, { value, configurable: true, writable: true });
  };
  const page = () => {
    const target = Object.assign(new EventTarget(), {
      visibilityState: 'visible',
      focused: true,
      hasFocus: () => target.focused,
    });
    const windowEvents = new EventTarget();
    put('document', target);
    put('addEventListener', windowEvents.addEventListener.bind(windowEvents));
    put('removeEventListener', windowEvents.removeEventListener.bind(windowEvents));
    return { target, windowEvents };
  };

  test('storage that is switched off or full is no storage', () => {
    put('localStorage', {
      getItem: () => {
        throw new RangeError('SecurityError');
      },
      setItem: () => {
        throw new RangeError('QuotaExceeded');
      },
    });
    const host = browserHost();
    expect(host.read('x')).toBeNull();
    host.write('x', 'y');
    host.forget();
  });

  /** As a browser has it: the keys are its own, the methods are not. */
  const storage = (kept: Record<string, string>) =>
    Object.assign(
      Object.create({
        getItem(this: Record<string, string>, key: string) {
          return this[key] ?? null;
        },
        setItem(this: Record<string, string>, key: string, value: string) {
          this[key] = value;
        },
        removeItem(this: Record<string, string>, key: string) {
          delete this[key];
        },
      }),
      kept,
    ) as Record<string, string>;

  test('storage keeps, and forgets all that is lol’s and nothing else', () => {
    const local = storage({ 'ultimate.theme': 'dark', 'lol.start': '{}', 'lol.draft.r/s': 'x' });
    const tab = storage({ 'lol.place': '#/join/x~secret', other: '1' });
    put('localStorage', local);
    put('sessionStorage', tab);
    const host = browserHost();
    host.write('lol.deck', 'y');
    expect(host.read('lol.deck')).toBe('y');
    host.forget();
    expect(host.read('lol.deck')).toBeNull();
    expect(Object.keys(local)).toEqual(['ultimate.theme']);
    expect(Object.keys(tab)).toEqual(['other']);
  });

  test('hears that another tab took a key away, not that it wrote one', () => {
    const { windowEvents } = page();
    let gone = 0;
    const stop = browserHost().onGone('lol.deck', () => {
      gone += 1;
    });
    const change = (key: string | null, newValue: string | null): void => {
      windowEvents.dispatchEvent(Object.assign(new Event('storage'), { key, newValue }));
    };
    change('lol.deck', 'more');
    change('lol.start', null);
    expect(gone).toBe(0);
    change('lol.deck', null);
    change(null, null);
    expect(gone).toBe(2);
    stop();
    change('lol.deck', null);
    expect(gone).toBe(2);
  });

  test('wakes when the network is back or somebody looks, not when they look away', () => {
    const { target, windowEvents } = page();
    const host = browserHost();
    const seen: string[] = [];
    const stop = [
      host.onWake(() => seen.push('wake')),
      host.onVisible(() => seen.push(host.visible() ? 'shown' : 'hidden')),
    ];
    windowEvents.dispatchEvent(new Event('online'));
    target.visibilityState = 'hidden';
    target.dispatchEvent(new Event('visibilitychange'));
    target.visibilityState = 'visible';
    target.dispatchEvent(new Event('visibilitychange'));
    windowEvents.dispatchEvent(new Event('pagehide'));
    expect(seen).toEqual(['wake', 'hidden', 'wake', 'shown', 'shown']);
    for (const each of stop) each();
    windowEvents.dispatchEvent(new Event('online'));
    target.dispatchEvent(new Event('visibilitychange'));
    expect(seen).toHaveLength(5);
  });

  test('is looked at while it is visible and its window has the focus', () => {
    const { target, windowEvents } = page();
    const host = browserHost();
    const seen: boolean[] = [];
    const stop = host.onVisible(() => seen.push(host.looked()));
    target.focused = false;
    windowEvents.dispatchEvent(new Event('blur'));
    expect(host.visible()).toBe(true);
    target.focused = true;
    windowEvents.dispatchEvent(new Event('focus'));
    target.visibilityState = 'hidden';
    target.dispatchEvent(new Event('visibilitychange'));
    expect(seen).toEqual([false, true, false]);
    stop();
    windowEvents.dispatchEvent(new Event('blur'));
    expect(seen).toHaveLength(3);
  });

  test('a part of a file carries the relay’s token and nothing of the hub', async () => {
    const asked: RequestInit[] = [];
    let status = 200;
    put('fetch', async (_: string, init: RequestInit) => {
      asked.push(init);
      return status === 200
        ? Response.json({ id: 'u', at: 3, path: null })
        : Response.json({ error: { code: 'not_member', message: 'Join first.' } }, { status });
    });
    const host = browserHost();
    const post = () =>
      host.post('https://relay.example.com/upload?at=0', { token: 't', body: new Blob(['abc']) });
    expect(await post()).toEqual({ id: 'u', at: 3, path: null });
    expect(asked[0]?.headers).toEqual({ authorization: 'Bearer t' });
    expect(asked[0]?.credentials).toBe('same-origin');
    status = 403;
    const refused = await post().catch(problemOf);
    expect(refused).toMatchObject({ code: 'not_member', message: 'Join first.' });
  });

  test('a socket is opened at the address, time and chance are the browser’s', async () => {
    const opened: string[] = [];
    put(
      'WebSocket',
      class {
        constructor(url: string) {
          opened.push(url);
        }
      },
    );
    const host = browserHost();
    host.connect('wss://relay.example.com/ws');
    expect(opened).toEqual(['wss://relay.example.com/ws']);
    expect(host.now()).toBeNumber();
    expect(host.random()).toBeWithin(0, 1);
    expect(host.online()).toBe(true);
    put('navigator', { onLine: false });
    expect(host.online()).toBe(false);
    await new Promise<void>((done) => void host.later(done, 1));
    host.later(() => expect.unreachable(), 1)();
  });
});
