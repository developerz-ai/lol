import { afterEach, describe, expect, mock, test } from 'bun:test';
import type { NavHost } from './nav';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { flush } = await import('solid-js');
const { createNav } = await import('./nav');
const { startHere } = await import('./start-here');

/** A window's history, as much of it as the deck uses. */
const aWindow = (hash = '') => {
  const entries: { state: unknown; hash: string }[] = [{ state: null, hash }];
  let at = 0;
  const heard = new Set<() => void>();
  const now = () => entries[at] ?? { state: null, hash: '' };
  const host: NavHost = {
    location: {
      get hash() {
        return now().hash;
      },
    },
    history: {
      get state() {
        return now().state;
      },
      pushState: (state, _, url) => {
        entries.splice(at + 1, entries.length, { state, hash: url ?? now().hash });
        at += 1;
      },
      replaceState: (state, _, url) => {
        entries[at] = { state, hash: url ?? now().hash };
      },
      back: () => {
        at = Math.max(0, at - 1);
        for (const each of heard) each();
      },
    },
    addEventListener: (_, listener) => void heard.add(listener),
    removeEventListener: (_, listener) => void heard.delete(listener),
  };
  return { host, entries: () => entries.length, heard };
};

const stops: (() => void)[] = [];
afterEach(() => {
  for (const stop of stops.splice(0)) stop();
});

const open = (hash?: string) => {
  const page = aWindow(hash);
  const nav = createNav(page.host);
  stops.push(() => nav.stop());
  const seen = () => {
    flush();
    return [page.host.location.hash, nav.sheet()?.name];
  };
  return { ...page, nav, seen };
};

describe('back', () => {
  test('of a link opened from outside is the fleet, not the page before the deck', () => {
    const { nav, seen, entries } = open('#/box/home/b1');
    nav.back();
    expect(seen()).toEqual(['#/', undefined]);
    expect(entries()).toBe(1);
  });

  test('goes where one came from', () => {
    const { nav, seen } = open();
    nav.go({ at: 'box', box: 'home/b1' });
    nav.go({ at: 'session', session: 'home/s1' });
    nav.back();
    expect(seen()).toEqual(['#/box/home/b1', undefined]);
    expect(nav.place()).toEqual({ at: 'box', box: 'home/b1' });
  });

  test('closes a sheet and stays on the page', () => {
    const { nav, seen, host } = open('#/box/home/b1');
    nav.open({ name: 'start' });
    expect(seen()).toEqual(['#/box/home/b1', 'start']);
    host.history.back();
    expect(seen()).toEqual(['#/box/home/b1', undefined]);
  });
});

describe('sheets', () => {
  test('one takes the place of another, and closing both is one step', () => {
    const { nav, seen, entries } = open();
    nav.close();
    nav.open({ name: 'switch' });
    nav.open({ name: 'keys' });
    expect(seen()).toEqual(['', 'keys']);
    expect(entries()).toBe(2);
    nav.close();
    expect(seen()).toEqual(['', undefined]);
  });

  test('going somewhere from a sheet takes its place in the history', () => {
    const { nav, seen, entries } = open();
    nav.open({ name: 'switch' });
    nav.go({ at: 'setup' });
    expect(entries()).toBe(2);
    nav.back();
    expect(seen()).toEqual(['', undefined]);
  });

  test('one that was open at a reload still closes', () => {
    const { nav, host, seen } = open('#/');
    host.history.replaceState({ deck: { depth: 0, sheet: { name: 'keys' } } }, '');
    nav.close();
    expect(seen()).toEqual(['#/', undefined]);
  });
});

test('going where one is, or in place of it, adds no step', () => {
  const { nav, entries, heard } = open('#/');
  nav.go({ at: 'fleet' });
  nav.go({ at: 'session', session: 'r/s' });
  nav.go({ at: 'session', session: 'r/s', tab: 'term' }, { replace: true });
  expect(entries()).toBe(2);
  nav.stop();
  expect(heard.size).toBe(0);
});

test('a new task begins where one is', () => {
  const session = { box: 'r/b', dir: '/srv/shop' };
  const deck = {
    session: (id: string) => (id === 'r/s' ? session : undefined),
  } as unknown as Parameters<typeof startHere>[0];
  expect(startHere(deck, { at: 'fleet' })).toEqual({ name: 'start' });
  expect(startHere(deck, { at: 'box', box: 'r/b' })).toEqual({ name: 'start', box: 'r/b' });
  expect(startHere(deck, { at: 'session', session: 'r/gone' })).toEqual({ name: 'start' });
  expect(startHere(deck, { at: 'session', session: 'r/s' })).toEqual({
    name: 'start',
    box: 'r/b',
    dir: '/srv/shop',
  });
});
