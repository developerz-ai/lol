// The deck as the page mounts it: a real store over a hub and a relay that are not there.
import { expect, test } from 'bun:test';
import { join } from 'node:path';
import { buildIslands } from '@ultimat3/cli';
import { mountIsland } from '@ultimat3/testing';
import { WHO_COOKIE } from '../../shared/who-is-here';
import { aBox, aSession, aSnapshot, FakeSocket, settle } from '../../test/relay';
import { furnish } from '../../test/stage';

const root = join(import.meta.dir, '..', '..', '..', '..');
const BUILD_MS = 240_000;
const SHOWN_MS = 10_000;
const RELAY = { id: 'r1', name: 'home', address: 'https://relay.example.com' };

const memory = (kept: Map<string, string>) => ({
  getItem: (key: string) => kept.get(key) ?? null,
  setItem: (key: string, value: string) => void kept.set(key, value),
  removeItem: (key: string) => void kept.delete(key),
});

const open = async (
  hub: (path: string) => Response,
  kept: Readonly<Record<string, string>> = {},
  before: {
    readonly local?: Readonly<Record<string, string>>;
    readonly here?: string;
  } = {},
) => {
  const sockets: FakeSocket[] = [];
  const left: string[] = [];
  const session = new Map(Object.entries(kept));
  const local = new Map(Object.entries(before.local ?? {}));
  const place = { hash: '', state: null as unknown };
  const screen = { content: 'width=device-width, initial-scale=1' };
  const viewport = {
    getAttribute: () => screen.content,
    setAttribute: (_: string, content: string) => {
      screen.content = content;
    },
  };
  const page = await mountIsland({
    build: buildIslands,
    root,
    file: 'apps/web/app/deck/deck.island.tsx',
    props: {},
    shell: '<p>…</p>',
    globals: {
      fetch: async (url: string | URL | Request) => hub(String(url)),
      WebSocket: class {
        constructor(url: string) {
          const socket = new FakeSocket(url);
          sockets.push(socket);
          // biome-ignore lint/correctness/noConstructorReturn: the test keeps hold of it
          return socket;
        }
      },
      sessionStorage: {
        ...memory(session),
        // The first thing it reads: the document is there by then.
        getItem: (key: string) => {
          furnish();
          // biome-ignore lint/suspicious/noDocumentCookie: the micro-DOM has only the property
          document.cookie = `${WHO_COOKIE}=${encodeURIComponent(before.here ?? 'gh:1')}`;
          document.hasFocus = () => true;
          document.querySelector = ((selector: string) =>
            selector === 'meta[name="viewport"]' ? viewport : null) as never;
          return session.get(key) ?? null;
        },
      },
      localStorage: Object.assign(Object.fromEntries(local), memory(local)),
      matchMedia: () => ({
        matches: false,
        addEventListener: () => undefined,
        removeEventListener: () => undefined,
      }),
      visualViewport: null,
      location: {
        get hash() {
          return place.hash;
        },
        // `assign` would leave this entry, and the password in it, behind the back button.
        replace: (to: string) => left.push(to),
      },
      history: {
        get state() {
          return place.state;
        },
        replaceState: (state: unknown, _: string, to?: string) => {
          place.state = state;
          if (to !== undefined) place.hash = to;
        },
      },
    },
  });
  const quiet = async (): Promise<void> => {
    for (let turn = 0; turn < 5; turn += 1) {
      await settle();
      await new Promise((done) => setImmediate(done));
      page.flush();
    }
  };
  /** A view is a file of its own, which comes when it comes. */
  const shows = async (words: string): Promise<void> => {
    const end = performance.now() + SHOWN_MS;
    while (!page.text('main').includes(words) && performance.now() < end) await quiet();
    expect(page.text('main')).toContain(words);
  };
  return { page, sockets, left, session, local, place, screen, quiet, shows };
};

test(
  'the first picture does not wait for the terminal, nor for more script than it needs',
  async () => {
    const file = 'apps/web/app/deck/deck.island.tsx';
    const built = await buildIslands(root, { only: file, development: false });
    const deck = built.chunks.find((chunk) => chunk.file === file);
    if (deck === undefined) expect.unreachable('the deck was not built');
    const later = new Set(deck.lazy);
    const codeAt = (url: string): string => built.assetAt(url)?.code ?? '';
    const first = [deck.code, ...deck.imports.filter((url) => !later.has(url)).map(codeAt)];
    const terminal = 'xterm-helper-textarea';
    expect(first.some((code) => code.includes(terminal))).toBe(false);
    expect([...later].some((url) => codeAt(url).includes(terminal))).toBe(true);
    // As the kit names the place for its notices: with them come the dialogs and menus.
    const notices = 'placement-';
    expect(first.some((code) => code.includes(notices))).toBe(false);
    expect([...later].some((url) => codeAt(url).includes(notices))).toBe(true);
    const bytes = first.reduce((sum, code) => sum + Bun.gzipSync(code).length, 0);
    // Up to 100 kB, because the kit is the owner's wish and has its price. Measured: 95 kB on
    // 2026-12-28, with its menus, dialogs, notices and fields after the page (`parts/later.ts`).
    // Props spread onto an element cost 2 kB here, also in a script that is loaded later, and props
    // spread onto a component beside others 2 kB more: Solid's own code for both is in this part.
    expect(bytes).toBeLessThan(100_000);
    expect(bytes).toBeGreaterThan(40_000);
  },
  BUILD_MS,
);

test(
  'signed out, it keeps the place and goes to where one signs in',
  async () => {
    const { page, left, session, sockets, quiet, place } = await open(() =>
      Response.json({ code: 'X_UNAUTHENTICATED', title: 'no', status: 401 }, { status: 401 }),
    );
    using _ = page;
    place.hash = '#/box/r1/b1';
    await quiet();
    expect(left).toEqual(['/sign-in']);
    expect(session.get('lol.place')).toBe('#/box/r1/b1');
    expect(sockets).toEqual([]);
  },
  BUILD_MS,
);

const ME = { uid: 'gh:1', login: 'ada', name: 'Ada', avatar: null };
/** What the last visit left, with whatever the relay had sent. */
const copy = (sessions: readonly unknown[]): string =>
  JSON.stringify({
    v: 1,
    me: ME,
    relays: [{ ...RELAY, seenAt: 1, info: null, boxes: [aBox('b1', { name: 'shop' })], sessions }],
  });
const away = () => Response.json({ code: 'X_DOWN', title: 'no', status: 503 }, { status: 503 });

test(
  'what a relay left here cannot lock its member out, with that relay offline as well',
  async () => {
    const local = {
      'lol.deck': copy([{ ...aSession('s1', 'b1'), goal: 5 }, aSession('s2', 'b1')]),
    };
    const { page, shows } = await open(away, {}, { local });
    using _ = page;
    await shows('shop');
    expect(page.text('main')).toContain('sell more');
    expect(page.text('aside')).toContain('Settings');
  },
  BUILD_MS,
);

test(
  'somebody else signed in: the first one’s place, servers and tasks are not for them',
  async () => {
    const { page, place, local, session, quiet } = await open(
      away,
      { 'lol.place': '#/join/relay.example.com~secret' },
      { local: { 'lol.deck': copy([aSession('s1', 'b1')]) }, here: 'gh:2' },
    );
    using _ = page;
    expect(place.hash).toBe('');
    expect(session.size).toBe(0);
    expect(page.el.textContent).not.toContain('shop');
    await quiet();
    expect(page.el.textContent).not.toContain('shop');
    expect(local.get('lol.deck') ?? '').not.toContain('shop');
  },
  BUILD_MS,
);

test(
  'back from the sign-in it is where one wanted to go, and shows what the relay says',
  async () => {
    const { page, sockets, session, local, place, screen, quiet, shows } = await open(
      (path) =>
        Response.json(
          path.includes('tart')
            ? { me: ME, relays: [RELAY] }
            : { token: 't', expiresAt: Date.now() + 3_600_000, notify: 'n' },
        ),
      { 'lol.place': '#/box/r1/b1' },
    );
    using _ = page;
    expect(place.hash).toBe('#/box/r1/b1');
    expect(session.size).toBe(0);
    // To the edges of a phone's glass, or every safe area is 0.
    expect(screen.content).toBe('width=device-width, initial-scale=1, viewport-fit=cover');
    await quiet();
    const [socket] = sockets;
    if (socket === undefined) expect.unreachable('no relay was asked');
    expect(socket.url).toBe('wss://relay.example.com/ws');
    socket.onopen?.();
    await quiet();
    await socket.answer(
      'hello',
      aSnapshot({ boxes: [aBox('b1', { name: 'shop' })], sessions: [aSession('s1', 'b1')] }),
    );
    await shows('shop');
    expect(page.text('main')).toContain('sell more');
    expect(page.text('main')).toContain('40%');
    page[Symbol.dispose]();
    // The next visit begins with it.
    expect(local.get('lol.deck')).toContain('sell more');
    expect(socket.closed).toBe(true);
  },
  BUILD_MS,
);
