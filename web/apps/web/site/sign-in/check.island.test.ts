// The button that asks whether somebody is a person, in a browser made up around it. What the frame
// says is said here by hand: nothing asks the real hCaptcha.
import { expect, test } from 'bun:test';
import { join } from 'node:path';
import { buildIslands } from '@ultimat3/cli';
import { mountIsland } from '@ultimat3/testing';
import { settle } from '../../test/relay';
import { checkStates } from './check.island.states';

const BUILD_MS = 240_000;
const START = 'https://hub.example.com/auth/sso/github';
const [state] = checkStates.states;

interface Place {
  /** What the hub answers, or that it does not. */
  readonly hub?: () => Response;
  readonly width?: number;
  readonly scheme?: 'light' | 'dark';
}

async function page({ hub, width = 303, scheme = 'light' }: Place = {}) {
  const went: string[] = [];
  const posted: { url: string; init: RequestInit }[] = [];
  const told: unknown[] = [];
  const timers = new Map<number, { run: () => void; ms: number }>();
  const win = new EventTarget();
  const island = await mountIsland({
    build: buildIslands,
    root: join(import.meta.dir, '../../../..'),
    file: checkStates.island,
    props: { ...state?.props },
    shell: '<div data-at="rest"><a href="/auth/sso/github">Sign in</a><p role="status"></p></div>',
    globals: {
      addEventListener: win.addEventListener.bind(win),
      removeEventListener: win.removeEventListener.bind(win),
      getComputedStyle: () => ({ colorScheme: scheme }),
      location: { origin: 'https://hub.example.com', assign: (to: string) => void went.push(to) },
      setTimeout: (run: () => void, ms: number) => {
        timers.set(timers.size + 1, { run, ms });
        return timers.size;
      },
      clearTimeout: (id: number) => void timers.delete(id),
      fetch: async (url: string, init: RequestInit) => {
        posted.push({ url, init });
        if (hub === undefined) throw new TypeError('Failed to fetch');
        return hub();
      },
    },
  });
  const slot = island.find('div');
  const button = island.find('a');
  if (slot === null || button === null) throw new TypeError('the shell is not there');
  Object.assign(slot, { clientWidth: width });
  Object.assign(button, { href: START });
  Object.assign(island.documentElement, { lang: 'en' });
  const source = { postMessage: (message: unknown) => void told.push(message) };
  const frame = () => island.find('iframe');
  return {
    island,
    went,
    posted,
    told,
    timers,
    frame,
    at: () => slot.dataset.at ?? 'rest',
    says: () => island.text('[role="status"]'),
    press: () => {
      let left = true;
      island.fire('a', 'click', { preventDefault: () => (left = false) });
      const drawn = frame();
      if (drawn !== null) {
        Object.assign(drawn, {
          contentWindow: source,
          focus: () => undefined,
          getBoundingClientRect: () => ({ left: 24, top: 440 }),
        });
      }
      return left;
    },
    hears: async (data: unknown, from: unknown = source) => {
      win.dispatchEvent(Object.assign(new Event('message'), { data, source: from }));
      await settle();
    },
    comesBack: (persisted: boolean) =>
      win.dispatchEvent(Object.assign(new Event('pageshow'), { persisted })),
  };
}

const sends = (to: string) => () => Response.json({ to });

test(
  'nothing is framed or asked before the press, and then once',
  async () => {
    const { island, frame, posted, press, at, says, timers } = await page();
    expect(frame()).toBeNull();
    expect(press()).toBe(false);
    press();
    expect(island.all('iframe')).toHaveLength(1);
    expect([at(), says()]).toEqual(['waits', 'One moment, a short check is loading.']);
    expect(posted).toEqual([]);
    expect([...timers.values()].map(({ ms }) => ms)).toEqual([30_000]);
  },
  BUILD_MS,
);

test(
  'the frame is asked for this page’s look, in the room there is, and may not lead it away',
  async () => {
    for (const [place, size, theme, width, height] of [
      [{ width: 303 }, 'normal', 'light', '303', '78'],
      [{ width: 280, scheme: 'dark' }, 'compact', 'dark', '160', '140'],
    ] as const) {
      const { frame, press } = await page(place);
      press();
      const drawn = frame() as unknown as Record<string, string>;
      const [address = '', asked = ''] = (drawn.src ?? '').split('#');
      expect(address).toBe('data:text/html,');
      expect(Object.fromEntries(new URLSearchParams(asked))).toEqual({
        siteKey: '10000000-ffff-ffff-ffff-000000000001',
        origin: 'https://hub.example.com',
        theme,
        size,
        language: 'en',
      });
      expect([drawn.width, drawn.height]).toEqual([width, height]);
      expect(drawn.title).toBe('Check that you are a person');
      expect(frame()?.getAttribute('sandbox')).not.toContain('top-navigation');
    }
  },
  BUILD_MS,
);

test(
  'a token is posted by itself, and the page goes where the hub says',
  async () => {
    const { at, frame, hears, posted, press, says, timers, went } = await page({
      hub: sends('https://github.com/login/oauth/authorize?state=1'),
    });
    press();
    await hears({ check: 'ready' });
    expect([at(), says(), timers.size]).toEqual(['shown', '', 0]);
    await hears({ check: 'passed', token: 'P1_token' });
    expect([at(), says()]).toEqual(['passed', 'Checked. On to GitHub…']);
    expect(frame()).toBeNull();
    expect(posted.map(({ url, init }) => [url, init.method, init.body])).toEqual([
      [START, 'POST', '{"token":"P1_token"}'],
    ]);
    expect(went).toEqual(['https://github.com/login/oauth/authorize?state=1']);
  },
  BUILD_MS,
);

test(
  'a challenge gets the whole window, and the box stays where it was',
  async () => {
    const { at, hears, press, told } = await page();
    press();
    await hears({ check: 'ready' });
    await hears({ check: 'opens' });
    expect([at(), told]).toEqual(['open', [{ left: 24, top: 440 }]]);
    await hears({ check: 'closes' });
    expect([at(), told.at(-1)]).toEqual(['shown', { left: 0, top: 0 }]);
  },
  BUILD_MS,
);

test(
  'only the frame is listened to',
  async () => {
    const { at, hears, posted, press } = await page();
    await hears({ check: 'passed', token: 'made up' });
    press();
    await hears({ check: 'passed', token: 'made up' }, {});
    expect([at(), posted]).toEqual(['waits', []]);
  },
  BUILD_MS,
);

test(
  'a check that does not come, at once or ever, is told to the hub, which says why',
  async () => {
    const failed = await page({ hub: sends('/sign-in?why=blocked') });
    failed.press();
    await failed.hears({ check: 'failed' });
    const late = await page({ hub: sends('/sign-in?why=blocked') });
    late.press();
    for (const { run } of late.timers.values()) run();
    await settle();
    for (const { frame, posted, went } of [failed, late]) {
      expect(frame()).toBeNull();
      expect(posted.map(({ init }) => init.body)).toEqual(['{"failed":true}']);
      expect(went).toEqual(['/sign-in?why=blocked']);
    }
  },
  BUILD_MS,
);

test(
  'an answer that is none leads to the link’s own page, which says what is wrong',
  async () => {
    for (const hub of [
      undefined,
      () => new Response('too many', { status: 429 }),
      () => new Response('<html>'),
      () => Response.json({}),
    ]) {
      const { hears, press, went } = await page(hub === undefined ? {} : { hub });
      press();
      await hears({ check: 'passed', token: 'P1_token' });
      expect(went).toEqual([START]);
    }
  },
  BUILD_MS,
);

test(
  'back from GitHub the button is there again',
  async () => {
    const { at, comesBack, frame, hears, press } = await page({
      hub: sends('https://github.com/'),
    });
    press();
    await hears({ check: 'passed', token: 'P1_token' });
    comesBack(false);
    expect(at()).toBe('passed');
    comesBack(true);
    expect(at()).toBe('rest');
    press();
    expect([at(), frame() === null]).toEqual(['waits', false]);
  },
  BUILD_MS,
);
