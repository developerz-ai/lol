import { afterEach, beforeEach, expect, test } from 'bun:test';
import { browserHost, isMac, later, onHand, onReturn, onTheme } from './browser-host';

const NAMES = [
  'document',
  'matchMedia',
  'getComputedStyle',
  'MutationObserver',
  'open',
  'addEventListener',
  'removeEventListener',
  'requestAnimationFrame',
  'cancelAnimationFrame',
] as const;

let own: Map<string, PropertyDescriptor | undefined>;
let page: EventTarget & { visibilityState: string; documentElement: object };
let win: EventTarget;
let system: EventTarget & { matches: boolean };
let watching: { run: () => void; watched: boolean }[];
let opened: unknown[][];
const colours: Record<string, string> = {};
/** What waits for the next frame; at most one does. */
let booked: Map<number, (at: number) => void>;
let still: boolean;

beforeEach(() => {
  own = new Map(NAMES.map((name) => [name, Object.getOwnPropertyDescriptor(globalThis, name)]));
  page = Object.assign(new EventTarget(), { visibilityState: 'visible', documentElement: {} });
  win = new EventTarget();
  system = Object.assign(new EventTarget(), { matches: true });
  watching = [];
  opened = [];
  booked = new Map();
  still = false;
  let frame = 0;
  const fakes: Record<(typeof NAMES)[number], unknown> = {
    document: page,
    matchMedia: (query: string) => (query.includes('reduced-motion') ? { matches: still } : system),
    getComputedStyle: () => ({ getPropertyValue: (name: string) => colours[name] ?? '' }),
    MutationObserver: class {
      readonly #entry;
      constructor(run: () => void) {
        this.#entry = { run, watched: false };
        watching.push(this.#entry);
      }
      observe(): void {
        this.#entry.watched = true;
      }
      disconnect(): void {
        this.#entry.watched = false;
      }
    },
    open: (...given: unknown[]) => void opened.push(given),
    addEventListener: win.addEventListener.bind(win),
    removeEventListener: win.removeEventListener.bind(win),
    requestAnimationFrame: (run: (at: number) => void) => {
      frame += 1;
      booked.set(frame, run);
      return frame;
    },
    cancelAnimationFrame: (id: number) => booked.delete(id),
  };
  for (const name of NAMES) {
    Object.defineProperty(globalThis, name, { value: fakes[name], configurable: true });
  }
});
afterEach(() => {
  for (const [name, was] of own) {
    if (was === undefined) Reflect.deleteProperty(globalThis, name);
    else Object.defineProperty(globalThis, name, was);
  }
});

test('an iPad with a keyboard has the keys of a Mac', () => {
  expect(isMac('Linux x86_64')).toBe(false);
  expect(isMac('Win32')).toBe(false);
  expect(isMac('MacIntel')).toBe(true);
  expect(isMac('iPad')).toBe(true);
});

test('what was called off does not happen', async () => {
  const did: string[] = [];
  const off = later(() => did.push('off'), 0);
  const done = new Promise<void>((resolve) => {
    later(() => {
      did.push('on');
      resolve();
    }, 0);
  });
  off();
  await done;
  expect(did).toEqual(['on']);
});

const paths = { dirs: () => [], find: async () => [], open: () => undefined };
const ACTS = { copy: () => undefined, visit: () => undefined, paths };

test('the terminal gets the page’s colours and font as they are at that moment', () => {
  const host = browserHost({} as HTMLElement, ACTS);
  expect(host.font).toBe('monospace');
  expect(host.hand).toBe(true);
  colours['--color-bg'] = '10 20 30';
  expect(host.theme().background).toBe('rgba(10, 20, 30, 1)');
  colours['--color-bg'] = '1 2 3';
  expect(host.theme().background).toBe('rgba(1, 2, 3, 1)');
  colours['--font-mono'] = ' "JetBrains Mono" ';
  expect(browserHost({} as HTMLElement, ACTS).font).toBe('"JetBrains Mono"');
});

test('its clock goes on, also while `Date` is set by somebody', async () => {
  const { now } = browserHost({} as HTMLElement, ACTS);
  const before = now();
  await Bun.sleep(5);
  expect(now()).toBeGreaterThan(before);
});

const draw = (at: number): void => {
  const all = [...booked.values()];
  booked.clear();
  for (const run of all) run(at);
};

test('a scroll that runs out hears how long each frame took, until it is told to stop', () => {
  const heard: number[] = [];
  const stop = browserHost({} as HTMLElement, ACTS).frames((ms) => {
    heard.push(ms);
    if (heard.length === 4) stop();
  });
  for (const at of [1000, 1016, 1033]) draw(at);
  // The page was not seen for a minute: it does not jump by that much.
  draw(61_033);
  expect(heard).toEqual([0, 16, 17, 100]);
  expect(booked.size).toBe(0);
});

test('who wants less motion gets none of it', () => {
  still = true;
  const stop = browserHost({} as HTMLElement, ACTS).frames(() => expect.unreachable());
  expect(booked.size).toBe(0);
  stop();
});

test('light and dark are told whoever turns them, until nobody listens', () => {
  let turned = 0;
  const stop = onTheme(() => {
    turned += 1;
  });
  watching[0]?.run();
  system.dispatchEvent(new Event('change'));
  expect(turned).toBe(2);
  stop();
  system.dispatchEvent(new Event('change'));
  expect([turned, watching[0]?.watched]).toEqual([2, false]);
});

test('coming back is told once the page is seen', () => {
  let back = 0;
  const stop = onReturn(() => {
    back += 1;
  });
  page.visibilityState = 'hidden';
  page.dispatchEvent(new Event('visibilitychange'));
  expect(back).toBe(0);
  page.visibilityState = 'visible';
  page.dispatchEvent(new Event('visibilitychange'));
  win.dispatchEvent(new Event('focus'));
  expect(back).toBe(2);
  stop();
  win.dispatchEvent(new Event('focus'));
  expect(back).toBe(2);
});

test('a key and a finger are a person, until nobody asks', () => {
  const el = new EventTarget();
  let touched = 0;
  const stop = onHand(el, () => {
    touched += 1;
  });
  el.dispatchEvent(new Event('keydown'));
  el.dispatchEvent(new Event('pointerdown'));
  el.dispatchEvent(new Event('input'));
  expect(touched).toBe(2);
  stop();
  el.dispatchEvent(new Event('keydown'));
  expect(touched).toBe(2);
});
