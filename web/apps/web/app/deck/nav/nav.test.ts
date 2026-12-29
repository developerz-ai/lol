import { afterEach, describe, expect, mock, test } from 'bun:test';
import type { NavHost } from './nav';
import type { Place } from './place';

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
  /** A click on a link: the browser makes the entry, and says so afterwards. */
  const click = (hash: string): void => {
    entries.splice(at + 1, entries.length, { state: null, hash });
    at += 1;
    for (const each of heard) each();
  };
  const forward = (): void => {
    at = Math.min(entries.length - 1, at + 1);
    for (const each of heard) each();
  };
  return { host, entries: () => entries.length, heard, click, forward };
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

test('what a sheet was opened for is not asked for again by a reload, and nothing is drawn anew', () => {
  const { host, nav, seen } = open();
  const files = { name: 'files', box: 'home/b1', of: 'home/s1', dir: '/w' } as const;
  nav.open({ ...files, at: { path: '/w/a.ts', kind: 'file', root: '/w' } });
  seen();
  const shown = nav.sheet();
  nav.settle(files);
  seen();
  expect(nav.sheet()).toBe(shown);
  const again = createNav(host);
  stops.push(() => again.stop());
  expect(again.sheet()).toEqual(files);
  // Closed by then: it does not come back.
  nav.close();
  nav.settle(files);
  expect(seen()).toEqual(['', undefined]);
});

test('what took a while to find out takes no place from what was opened since', () => {
  const { nav, seen } = open();
  nav.open({ name: 'keys' });
  // Told before anything is drawn, as while the script of that sheet is on its way.
  nav.open({ name: 'switch' }, { late: true });
  expect(seen()).toEqual(['', 'keys']);
  nav.close();
  nav.open({ name: 'switch' }, { late: true });
  expect(seen()).toEqual(['', 'switch']);
});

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

  test('goes where one came from by a link too', () => {
    const { nav, seen, click } = open('#/box/home/b1');
    click('#/session/home/s1');
    click('#/session/home/s2');
    expect(seen()).toEqual(['#/session/home/s2', undefined]);
    nav.back();
    expect(seen()).toEqual(['#/session/home/s1', undefined]);
    nav.back();
    nav.back();
    // Before the first of them lies what was there before the deck.
    expect(seen()).toEqual(['#/', undefined]);
  });

  test('passes by what is over, and once only', () => {
    const { nav, seen, click } = open('#/session/home/s0');
    const over = (place: Place): boolean => place.at === 'session' && place.session !== 'home/ok';
    for (const id of ['ok', 's1', 's2']) click(`#/session/home/${id}`);
    nav.back(over);
    expect(seen()).toEqual(['#/session/home/ok', undefined]);
    nav.back();
    expect(seen()).toEqual(['#/session/home/s0', undefined]);
    nav.back(over);
    expect(seen()).toEqual(['#/', undefined]);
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

  describe('a browser takes the step back of one that is closed only later', () => {
    /** With a sheet that was just closed. `land` is the browser, taking the steps it was asked for. */
    const closing = () => {
      const world = open('#/box/home/b1');
      const { history } = world.host;
      const { back } = history;
      const asked: (() => void)[] = [];
      Object.assign(history, { back: () => void asked.push(back) });
      /** Answers how many. */
      const land = (): number => {
        const steps = asked.splice(0);
        for (const step of steps) step();
        return steps.length;
      };
      world.nav.open({ name: 'keys' });
      world.nav.close();
      return { ...world, land };
    };
    const HERE = '#/box/home/b1';

    test('until then it has no more keys', () => {
      const { seen, land, host } = closing();
      expect(seen()).toEqual([HERE, undefined]);
      land();
      expect(seen()).toEqual([HERE, undefined]);
      expect(host.history.state).toEqual({ deck: { depth: 0 } });
    });

    test('the next one stays, as it is, and closing it is one step', () => {
      const { nav, seen, land, entries } = closing();
      nav.open({ name: 'start', text: 'typed' });
      expect(seen()).toEqual([HERE, 'start']);
      const drawn = nav.sheet();
      land();
      seen();
      expect(nav.sheet()).toBe(drawn);
      expect(entries()).toBe(2);
      nav.close();
      land();
      expect(seen()).toEqual([HERE, undefined]);
      nav.back();
      expect(seen()).toEqual(['#/', undefined]);
    });

    test('one that is closed as well by then takes no second step', () => {
      const { nav, seen, land, host } = closing();
      nav.close();
      nav.open({ name: 'switch' });
      nav.close();
      nav.close();
      expect(land()).toBe(1);
      expect(seen()).toEqual([HERE, undefined]);
      expect(host.history.state).toEqual({ deck: { depth: 0 } });
    });

    test('"Back" by then is a step of its own, and does not lead out of the deck', () => {
      const { nav, seen, land } = closing();
      nav.back();
      expect(land()).toBe(1);
      expect(seen()).toEqual(['#/', undefined]);
    });

    test('the page under it may move on', () => {
      const { nav, seen, land, entries } = closing();
      nav.go({ at: 'box', box: 'home/b2' }, { replace: true });
      land();
      expect(seen()).toEqual(['#/box/home/b2', undefined]);
      nav.go({ at: 'settings' });
      expect(entries()).toBe(2);
    });

    test('somewhere else one stays, and comes back from', () => {
      const { nav, seen, land, entries } = closing();
      nav.go({ at: 'settings' });
      land();
      expect(seen()).toEqual(['#/settings', undefined]);
      expect(entries()).toBe(2);
      nav.back();
      land();
      expect(seen()).toEqual([HERE, undefined]);
    });

    test('also where a link leads', () => {
      const { seen, land, click } = closing();
      click('#/settings');
      land();
      expect(seen()).toEqual(['#/settings', undefined]);
    });
  });

  test('one that was open at a reload still closes', () => {
    const { nav, host, seen } = open('#/');
    host.history.replaceState({ deck: { depth: 0, sheet: { name: 'keys' } } }, '');
    nav.close();
    expect(seen()).toEqual(['#/', undefined]);
  });
});

test('the page moves on under a sheet: that stays, with what is typed in it', () => {
  const { nav, seen, entries } = open('#/session/r/s1');
  nav.open({ name: 'start', box: 'r/b' });
  seen();
  const sheet = nav.sheet();
  nav.go({ at: 'session', session: 'r/s2' }, { replace: true });
  expect(seen()).toEqual(['#/session/r/s2', 'start']);
  // The same one: another object would be drawn anew, and empty.
  expect(nav.sheet()).toBe(sheet as never);
  expect(entries()).toBe(2);
  // Under the sheet is where it went, not where it was: what is there may be over.
  nav.close();
  expect(seen()).toEqual(['#/session/r/s2', undefined]);
  nav.back();
  expect(seen()).toEqual(['#/', undefined]);
});

test('the step before a sheet is told once where the page went on: later it knows better', () => {
  const { nav, seen, forward } = open('#/session/r/s1');
  nav.open({ name: 'start', box: 'r/b' });
  nav.go({ at: 'session', session: 'r/s2' }, { replace: true });
  nav.go({ at: 'session', session: 'r/s3' }, { replace: true });
  nav.close();
  expect(seen()).toEqual(['#/session/r/s3', undefined]);
  nav.go({ at: 'session', session: 'r/s4' }, { replace: true });
  forward();
  expect(seen()).toEqual(['#/session/r/s3', 'start']);
  nav.close();
  expect(seen()).toEqual(['#/session/r/s4', undefined]);
});

test('open again by Forward, a sheet is over a page that can go on once more', () => {
  const { nav, seen, forward } = open('#/session/r/s1');
  nav.open({ name: 'start', box: 'r/b' });
  nav.go({ at: 'session', session: 'r/s2' }, { replace: true });
  nav.close();
  forward();
  nav.go({ at: 'session', session: 'r/s3' }, { replace: true });
  nav.close();
  expect(seen()).toEqual(['#/session/r/s3', undefined]);
  // Also when the page went on by itself in between.
  nav.go({ at: 'session', session: 'r/s4' }, { replace: true });
  forward();
  nav.go({ at: 'session', session: 'r/s5' }, { replace: true });
  nav.close();
  expect(seen()).toEqual(['#/session/r/s5', undefined]);
});

test('the page that moved on under a sheet is the one before what comes of the sheet', () => {
  const page = open('#/');
  page.nav.go({ at: 'session', session: 'r/s1' });
  page.nav.open({ name: 'start', box: 'r/b' });
  page.nav.go({ at: 'session', session: 'r/s2' }, { replace: true });
  // Also after a reload.
  page.nav.stop();
  const nav = createNav(page.host);
  stops.push(() => nav.stop());
  nav.open({ name: 'switch' });
  nav.go({ at: 'session', session: 'r/new' });
  nav.back();
  flush();
  expect(page.host.location.hash).toBe('#/session/r/s2');
  expect(nav.place()).toEqual({ at: 'session', session: 'r/s2' });
  nav.back();
  flush();
  expect(page.host.location.hash).toBe('#/');
});

test('a sheet that is answered goes at once, and what comes of it takes its step', () => {
  const { nav, seen, entries, host } = open('#/');
  let back = 0;
  const { history } = host;
  const usual = history.back;
  Object.assign(history, {
    back: () => {
      back += 1;
      usual();
    },
  });
  nav.close({ stay: true });
  nav.open({ name: 'switch', pick: 'terminal' });
  nav.close({ stay: true });
  expect(seen()).toEqual(['#/', undefined]);
  nav.go({ at: 'session', session: 'r/s' });
  expect(seen()).toEqual(['#/session/r/s', undefined]);
  expect(entries()).toBe(2);
  // A browser would take that step only later, from wherever one is then.
  expect(back).toBe(0);
  nav.back();
  expect(seen()).toEqual(['#/', undefined]);
  // Another sheet in place of the answer: one step as well.
  nav.open({ name: 'switch' });
  nav.close({ stay: true });
  nav.open({ name: 'keys' });
  nav.close();
  expect(seen()).toEqual(['#/', undefined]);
  expect(entries()).toBe(2);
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
  // The button of a server: what is in view counts where it is on that one.
  expect(startHere(deck, { at: 'session', session: 'r/s' }, 'r/b')).toMatchObject({
    dir: '/srv/shop',
  });
  expect(startHere(deck, { at: 'session', session: 'r/s' }, 'r/b2')).toEqual({
    name: 'start',
    box: 'r/b2',
  });
});
